/*
 * - It registers itself with the Name Server on startup.
 * - It listens on its own port for commands (from NM or Clients).
 * - Its main job is to store, read, and write file *content*.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <time.h>
#include <fcntl.h>

#include "logger.h"

// The NM's address is hardcoded, as per project spec
#define NM_IP "127.0.0.1"
#define NM_PORT 8080
#define MAX_CONNECTIONS 10
#define MAX_BUFFER 1024

volatile sig_atomic_t server_running = 1;
int server_sock_fd; // This SS's *own* listening socket
pthread_mutex_t file_mutex = PTHREAD_MUTEX_INITIALIZER;
char storage_dir[256]; // Dynamic storage directory based on port

// Sentence lock structure
typedef struct {
    char filename[256];
    int sentence_idx;
    char username[100];
    int sock_fd;
    time_t lock_time;
} SentenceLock;

#define MAX_LOCKS 100
SentenceLock active_locks[MAX_LOCKS];
int num_locks = 0;
pthread_mutex_t locks_mutex = PTHREAD_MUTEX_INITIALIZER;

// Check if sentence is locked
int is_sentence_locked(const char* filename, int sentence_idx, const char* username) {
    pthread_mutex_lock(&locks_mutex);
    for (int i = 0; i < num_locks; i++) {
        if (strcmp(active_locks[i].filename, filename) == 0 && 
            active_locks[i].sentence_idx == sentence_idx) {
            // Check if it's locked by someone else
            if (strcmp(active_locks[i].username, username) != 0) {
                pthread_mutex_unlock(&locks_mutex);
                return 1; // Locked by another user
            }
        }
    }
    pthread_mutex_unlock(&locks_mutex);
    return 0; // Not locked or locked by same user
}

// Acquire sentence lock
int acquire_sentence_lock(const char* filename, int sentence_idx, const char* username, int sock_fd) {
    pthread_mutex_lock(&locks_mutex);
    
    // Check if already locked by someone else
    for (int i = 0; i < num_locks; i++) {
        if (strcmp(active_locks[i].filename, filename) == 0 && 
            active_locks[i].sentence_idx == sentence_idx &&
            strcmp(active_locks[i].username, username) != 0) {
            pthread_mutex_unlock(&locks_mutex);
            return 0; // Lock failed
        }
    }
    
    // Acquire lock
    if (num_locks < MAX_LOCKS) {
        strcpy(active_locks[num_locks].filename, filename);
        active_locks[num_locks].sentence_idx = sentence_idx;
        strcpy(active_locks[num_locks].username, username);
        active_locks[num_locks].sock_fd = sock_fd;
        active_locks[num_locks].lock_time = time(NULL);
        num_locks++;
    }
    
    pthread_mutex_unlock(&locks_mutex);
    return 1; // Lock acquired
}

// Release sentence lock
void release_sentence_lock(const char* filename, int sentence_idx, const char* username) {
    pthread_mutex_lock(&locks_mutex);
    
    for (int i = 0; i < num_locks; i++) {
        if (strcmp(active_locks[i].filename, filename) == 0 && 
            active_locks[i].sentence_idx == sentence_idx &&
            strcmp(active_locks[i].username, username) == 0) {
            // Remove this lock by shifting remaining locks
            for (int j = i; j < num_locks - 1; j++) {
                active_locks[j] = active_locks[j + 1];
            }
            num_locks--;
            break;
        }
    }
    
    pthread_mutex_unlock(&locks_mutex);
}

// Release all locks held by a socket (for Ctrl+C cleanup)
void release_all_locks_for_socket(int sock_fd) {
    pthread_mutex_lock(&locks_mutex);
    
    int i = 0;
    while (i < num_locks) {
        if (active_locks[i].sock_fd == sock_fd) {
            // Remove this lock
            for (int j = i; j < num_locks - 1; j++) {
                active_locks[j] = active_locks[j + 1];
            }
            num_locks--;
        } else {
            i++;
        }
    }
    
    pthread_mutex_unlock(&locks_mutex);
}

void handle_sigint(int sig __attribute__((unused))) {
    log_message("INFO", "SIGINT received. Shutting down Storage Server gracefully.");
    server_running = 0;
    close(server_sock_fd);
    // TODO: Send de-registration message to Name Server
}

// Initialize storage directory and scan existing files
void init_storage(char* file_list, size_t max_size __attribute__((unused))) {
    // Create storage directory if it doesn't exist
    struct stat st = {0};
    if (stat(storage_dir, &st) == -1) {
        mkdir(storage_dir, 0700);
        char log_buf[MAX_BUFFER];
        snprintf(log_buf, sizeof(log_buf), "Created storage directory: %s", storage_dir);
        log_message("INFO", log_buf);
    }
    
    // Scan for existing files
    DIR* dir = opendir(storage_dir);
    if (dir == NULL) {
        log_message("ERROR", "Cannot open storage directory");
        file_list[0] = '\0';
        return;
    }
    
    struct dirent* entry;
    int first = 1;
    file_list[0] = '\0';
    
    while ((entry = readdir(dir)) != NULL) {
        // Skip . and ..
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        
        // Add to file list
        if (!first) {
            strcat(file_list, ",");
        }
        strcat(file_list, entry->d_name);
        first = 0;
    }
    
    closedir(dir);
    
    char log_buf[MAX_BUFFER];
    if (strlen(file_list) > 0) {
        snprintf(log_buf, sizeof(log_buf), "Found existing files: %s", file_list);
    } else {
        snprintf(log_buf, sizeof(log_buf), "No existing files found");
    }
    log_message("INFO", log_buf);
}

// Handle CREATE command from Name Server
void handle_create(int sock_fd, const char* filename, const char* owner) {
    char filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    
    pthread_mutex_lock(&file_mutex);
    
    // Check if file already exists
    if (access(filepath, F_OK) == 0) {
        send(sock_fd, "ERROR: File already exists\n", 27, 0);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create empty file (no metadata header)
    FILE* file = fopen(filepath, "w");
    if (file == NULL) {
        send(sock_fd, "ERROR: Cannot create file\n", 26, 0);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_mutex);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Created file: %s (owner: %s)", filename, owner);
    log_message("INFO", log_buf);
    
    send(sock_fd, "CREATE_OK\n", 10, 0);
}

// Split text into sentences (delimited by . ! ?)
int split_sentences(const char* text, char sentences[][MAX_BUFFER * 2], int max_sentences) {
    int count = 0;
    const char* ptr = text;
    char current[MAX_BUFFER * 2] = {0};
    int pos = 0;
    
    while (*ptr && count < max_sentences) {
        current[pos++] = *ptr;
        
        // Check for sentence delimiters
        if (*ptr == '.' || *ptr == '!' || *ptr == '?') {
            // Skip trailing spaces
            ptr++;
            while (*ptr == ' ') {
                current[pos++] = *ptr++;
            }
            current[pos] = '\0';
            
            // Trim leading/trailing spaces
            char* start = current;
            while (*start == ' ') start++;
            strcpy(sentences[count], start);
            count++;
            pos = 0;
            memset(current, 0, sizeof(current));
            continue;
        }
        ptr++;
    }
    
    // Handle remaining text without delimiter
    if (pos > 0) {
        current[pos] = '\0';
        char* start = current;
        while (*start == ' ') start++;
        if (strlen(start) > 0) {
            strcpy(sentences[count], start);
            count++;
        }
    }
    
    return count;
}

// Split sentence into words
int split_words(const char* sentence, char words[][MAX_BUFFER], int max_words) {
    int count = 0;
    char temp[MAX_BUFFER * 2];
    strncpy(temp, sentence, sizeof(temp) - 1);
    temp[sizeof(temp) - 1] = '\0';
    
    char* token = strtok(temp, " \t\n");
    while (token && count < max_words) {
        strcpy(words[count], token);
        count++;
        token = strtok(NULL, " \t\n");
    }
    
    return count;
}

// Handle WRITE command with sentence/word indexing and locking
// NOTE: Lock should already be acquired by caller before calling this function
void handle_write(int sock_fd, const char* filename, int sentence_idx, const char* write_data, const char* username) {
    char filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    
    char temp_filepath[MAX_BUFFER];
    snprintf(temp_filepath, sizeof(temp_filepath), "%s/%s.tmp", storage_dir, filename);
    
    // Lock should already be held by caller - just verify file access
    pthread_mutex_lock(&file_mutex);
    
    // Check if file exists
    if (access(filepath, F_OK) != 0) {
        send(sock_fd, "ERROR: File not found\n", 22, 0);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read current file content (no metadata to skip)
    FILE* file = fopen(filepath, "r");
    if (file == NULL) {
        send(sock_fd, "ERROR: Cannot open file\n", 24, 0);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read actual content
    char content[MAX_BUFFER * 10] = {0};
    char temp[MAX_BUFFER];
    while (fgets(temp, sizeof(temp), file)) {
        strcat(content, temp);
    }
    fclose(file);
    
    // Remove trailing newlines/spaces
    int len = strlen(content);
    while (len > 0 && (content[len-1] == '\n' || content[len-1] == ' ')) {
        content[--len] = '\0';
    }
    
    // Split into sentences - use dynamic allocation to avoid stack overflow
    char (*sentences)[MAX_BUFFER * 2] = malloc(100 * sizeof(*sentences));
    if (sentences == NULL) {
        send(sock_fd, "ERROR: Memory allocation failed\n", 32, 0);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    int num_sentences = split_sentences(content, sentences, 100);
    
    // Check sentence index - must be within existing sentences (can't skip)
    if (sentence_idx < 0 || sentence_idx >= num_sentences) {
        send(sock_fd, "ERROR: Sentence index out of range.\n", 36, 0);
        free(sentences);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Process write operations from write_data
    // Format: "<word_idx> <words>\n<word_idx> <words>\n..."
    char write_copy[MAX_BUFFER * 4];
    strncpy(write_copy, write_data, sizeof(write_copy) - 1);
    write_copy[sizeof(write_copy) - 1] = '\0';
    
    char* line_ptr = strtok(write_copy, "\n");
    while (line_ptr) {
        // Parse: word_idx words...
        int word_idx = atoi(line_ptr);
        char* words_start = line_ptr;
        while (*words_start && *words_start != ' ') words_start++;
        if (*words_start) words_start++; // Skip space
        
        // Insert words into existing sentence - use dynamic allocation
        char (*words)[MAX_BUFFER] = malloc(500 * sizeof(*words));
        if (words == NULL) {
            send(sock_fd, "ERROR: Memory allocation failed\n", 32, 0);
            free(sentences);
            release_sentence_lock(filename, sentence_idx, username);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        int num_words = split_words(sentences[sentence_idx], words, 500);
        
        if (word_idx < 0 || word_idx > num_words) {
            send(sock_fd, "ERROR: Word index out of range.\n", 32, 0);
            free(words);
            free(sentences);
            release_sentence_lock(filename, sentence_idx, username);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        // Split new words to insert
        char (*new_words)[MAX_BUFFER] = malloc(100 * sizeof(*new_words));
        if (new_words == NULL) {
            send(sock_fd, "ERROR: Memory allocation failed\n", 32, 0);
            free(words);
            free(sentences);
            release_sentence_lock(filename, sentence_idx, username);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        int num_new_words = split_words(words_start, new_words, 100);
        
        // Rebuild sentence with inserted words
        char new_sentence[MAX_BUFFER * 2] = {0};
        int pos = 0;
        
        // Add words before insertion point
        for (int i = 0; i < word_idx; i++) {
            if (pos > 0) strcat(new_sentence, " ");
            strcat(new_sentence, words[i]);
            pos++;
        }
        
        // Check if new words contain sentence delimiter
        int has_delimiter = 0;
        char remaining_after_delim[MAX_BUFFER * 2] = {0};
        
        for (int i = 0; i < num_new_words; i++) {
            int word_len = strlen(new_words[i]);
            if (word_len > 0 && (new_words[i][word_len-1] == '.' || 
                new_words[i][word_len-1] == '!' || new_words[i][word_len-1] == '?')) {
                has_delimiter = 1;
                // Add this word to current sentence
                if (pos > 0) strcat(new_sentence, " ");
                strcat(new_sentence, new_words[i]);
                pos++;
                
                // Collect remaining new words for new sentence
                for (int j = i + 1; j < num_new_words; j++) {
                    if (strlen(remaining_after_delim) > 0) strcat(remaining_after_delim, " ");
                    strcat(remaining_after_delim, new_words[j]);
                }
                break;
            } else {
                if (pos > 0) strcat(new_sentence, " ");
                strcat(new_sentence, new_words[i]);
                pos++;
            }
        }
        
        // Add remaining original words
        for (int i = word_idx; i < num_words; i++) {
            if (pos > 0) strcat(new_sentence, " ");
            strcat(new_sentence, words[i]);
            pos++;
        }
        
        strcpy(sentences[sentence_idx], new_sentence);
        
        // If delimiter found, insert new sentence after current
        if (has_delimiter && strlen(remaining_after_delim) > 0) {
            // Shift sentences down
            for (int i = num_sentences; i > sentence_idx + 1; i--) {
                strcpy(sentences[i], sentences[i-1]);
            }
            strcpy(sentences[sentence_idx + 1], remaining_after_delim);
            num_sentences++;
        }
        
        // Free the dynamically allocated word arrays
        free(new_words);
        free(words);
        
        line_ptr = strtok(NULL, "\n");
    }
    
    // Write to TEMPORARY swap file first (for concurrent write protection)
    file = fopen(temp_filepath, "w");
    if (file == NULL) {
        send(sock_fd, "ERROR: Cannot create temporary file\n", 36, 0);
        free(sentences);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Write sentences to temp file (no metadata)
    int total_chars = 0;
    int total_words = 0;
    
    for (int i = 0; i < num_sentences; i++) {
        fprintf(file, "%s", sentences[i]);
        
        // Count characters and words for this sentence
        total_chars += strlen(sentences[i]);
        
        // Count words in sentence
        char temp_sent[MAX_BUFFER * 2];
        strcpy(temp_sent, sentences[i]);
        char* token = strtok(temp_sent, " \t\n");
        while (token) {
            total_words++;
            token = strtok(NULL, " \t\n");
        }
        
        if (i < num_sentences - 1) {
            // Add space if next sentence doesn't start with delimiter
            if (sentences[i+1][0] != '.' && sentences[i+1][0] != '!' && sentences[i+1][0] != '?') {
                fprintf(file, " ");
                total_chars++;
            }
        }
    }
    
    fclose(file);
    
    // Create backup for UNDO BEFORE modifying (copy CURRENT file to .bak)
    char backup_filepath[MAX_BUFFER];
    snprintf(backup_filepath, sizeof(backup_filepath), "%s/%s.bak", storage_dir, filename);
    
    // Copy CURRENT file to backup (this preserves the previous version)
    FILE* src = fopen(filepath, "r");
    FILE* dst = fopen(backup_filepath, "w");
    if (src && dst) {
        char buf[MAX_BUFFER];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
            fwrite(buf, 1, n, dst);
        }
    }
    if (src) fclose(src);
    if (dst) fclose(dst);
    
    // Atomically move temp file to actual file (this is the critical section)
    if (rename(temp_filepath, filepath) != 0) {
        send(sock_fd, "ERROR: Cannot finalize write operation\n", 39, 0);
        unlink(temp_filepath); // Clean up temp file
        free(sentences);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Free dynamically allocated memory
    free(sentences);
    
    // Release sentence lock
    release_sentence_lock(filename, sentence_idx, username);
    
    pthread_mutex_unlock(&file_mutex);
    
    // Send statistics update to Name Server
    int nm_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (nm_sock >= 0) {
        struct sockaddr_in nm_addr;
        memset(&nm_addr, 0, sizeof(nm_addr));
        nm_addr.sin_family = AF_INET;
        nm_addr.sin_port = htons(NM_PORT);
        inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr);
        
        if (connect(nm_sock, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) == 0) {
            char update_msg[MAX_BUFFER];
            snprintf(update_msg, sizeof(update_msg), 
                    "UPDATE_STATS %s %d %d %ld\n", 
                    filename, total_words, total_chars, time(NULL));
            send(nm_sock, update_msg, strlen(update_msg), 0);
            close(nm_sock);
        }
    }
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), 
            "Wrote to file: %s (sentence %d) - %d words, %d chars", 
            filename, sentence_idx, total_words, total_chars);
    log_message("INFO", log_buf);
    
    send(sock_fd, "Write Successful!\n", 18, 0);
}

// Handle READ command
void handle_read(int sock_fd, const char* filename) {
    char filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    
    pthread_mutex_lock(&file_mutex);
    
    // Check if file exists
    if (access(filepath, F_OK) != 0) {
        send(sock_fd, "ERROR: File not found\n", 22, 0);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Open file for reading
    FILE* file = fopen(filepath, "r");
    if (file == NULL) {
        send(sock_fd, "ERROR: Cannot open file\n", 24, 0);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Send file content directly (no metadata to skip)
    send(sock_fd, "READ_OK\n", 8, 0);
    
    char buffer[MAX_BUFFER];
    size_t bytes_read;
    while ((bytes_read = fread(buffer, 1, sizeof(buffer) - 1, file)) > 0) {
        buffer[bytes_read] = '\0';
        send(sock_fd, buffer, bytes_read, 0);
    }
    
    send(sock_fd, "\nEND_OF_FILE\n", 13, 0);
    
    fclose(file);
    pthread_mutex_unlock(&file_mutex);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Read file: %s", filename);
    log_message("INFO", log_buf);
}

// Handle connection from client/NM
void* handle_client_connection(void* arg) {
    int client_sock_fd = *(int*)arg;
    free(arg);
    
    // Get client information
    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);
    getpeername(client_sock_fd, (struct sockaddr*)&client_addr, &addr_len);
    char client_ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, INET_ADDRSTRLEN);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Client connected from %s:%d", client_ip, ntohs(client_addr.sin_port));
    log_message("INFO", log_buf);
    
    char buffer[MAX_BUFFER];
    ssize_t bytes_read;
    
    while ((bytes_read = read(client_sock_fd, buffer, sizeof(buffer) - 1)) > 0) {
        buffer[bytes_read] = '\0';
        buffer[strcspn(buffer, "\n")] = 0;
        
        char log_buf[MAX_BUFFER];
        snprintf(log_buf, sizeof(log_buf), "Received command: %s", buffer);
        log_message("DEBUG", log_buf);
        
        // Parse command
        if (strncmp(buffer, "CREATE ", 7) == 0) {
            // Format: CREATE <filename> <owner>
            char* token = strtok(buffer + 7, " ");
            char* filename = token;
            token = strtok(NULL, " ");
            char* owner = token ? token : "unknown";
            
            handle_create(client_sock_fd, filename, owner);
            
        } else if (strncmp(buffer, "WRITE ", 6) == 0) {
            // Format: WRITE <filename> <sentence_idx> <username>
            char* token = strtok(buffer + 6, " ");
            char* filename = token;
            token = strtok(NULL, " ");
            int sentence_idx = token ? atoi(token) : 0;
            token = strtok(NULL, " ");
            char* username = token ? token : "unknown";
            
            // Copy to safe buffers
            char filename_copy[256];
            char username_copy[100];
            strncpy(filename_copy, filename, sizeof(filename_copy) - 1);
            strncpy(username_copy, username, sizeof(username_copy) - 1);
            filename_copy[sizeof(filename_copy) - 1] = '\0';
            username_copy[sizeof(username_copy) - 1] = '\0';
            
            // Check if sentence is locked by another user IMMEDIATELY
            if (is_sentence_locked(filename_copy, sentence_idx, username_copy)) {
                send(client_sock_fd, "ERROR: Sentence is locked by another user\n", 42, 0);
                char log_buf[MAX_BUFFER];
                snprintf(log_buf, sizeof(log_buf), "WRITE blocked: sentence %d of %s locked by another user", sentence_idx, filename_copy);
                log_message("WARN", log_buf);
                continue; // Don't process further, go back to reading next command
            }
            
            // Try to acquire lock BEFORE reading data
            if (!acquire_sentence_lock(filename_copy, sentence_idx, username_copy, client_sock_fd)) {
                send(client_sock_fd, "ERROR: Could not acquire lock\n", 30, 0);
                char log_buf[MAX_BUFFER];
                snprintf(log_buf, sizeof(log_buf), "WRITE failed to acquire lock: sentence %d of %s", sentence_idx, filename_copy);
                log_message("WARN", log_buf);
                continue;
            }
            
            // Lock acquired! Send READY signal to client
            send(client_sock_fd, "LOCK_ACQUIRED\n", 14, 0);
            
            char log_buf2[MAX_BUFFER];
            snprintf(log_buf2, sizeof(log_buf2), "Lock acquired by %s for sentence %d of %s", username_copy, sentence_idx, filename_copy);
            log_message("INFO", log_buf2);
            
            // Open/create temp file immediately
            char filepath[MAX_BUFFER];
            char temp_filepath[MAX_BUFFER];
            snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename_copy);
            snprintf(temp_filepath, sizeof(temp_filepath), "%s/%s.tmp", storage_dir, filename_copy);
            
            // Read current file content and prepare for incremental writes
            pthread_mutex_lock(&file_mutex);
            
            // Check if file exists
            if (access(filepath, F_OK) != 0) {
                send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                release_sentence_lock(filename_copy, sentence_idx, username_copy);
                pthread_mutex_unlock(&file_mutex);
                continue;
            }
            
            // Read current content
            FILE* file = fopen(filepath, "r");
            if (file == NULL) {
                send(client_sock_fd, "ERROR: Cannot open file\n", 24, 0);
                release_sentence_lock(filename_copy, sentence_idx, username_copy);
                pthread_mutex_unlock(&file_mutex);
                continue;
            }
            
            char content[MAX_BUFFER * 10] = {0};
            char temp[MAX_BUFFER];
            while (fgets(temp, sizeof(temp), file)) {
                strcat(content, temp);
            }
            fclose(file);
            
            // Remove trailing newlines/spaces
            int len = strlen(content);
            while (len > 0 && (content[len-1] == '\n' || content[len-1] == ' ')) {
                content[--len] = '\0';
            }
            
            // Split into sentences
            char (*sentences)[MAX_BUFFER * 2] = malloc(100 * sizeof(*sentences));
            if (sentences == NULL) {
                send(client_sock_fd, "ERROR: Memory allocation failed\n", 32, 0);
                release_sentence_lock(filename_copy, sentence_idx, username_copy);
                pthread_mutex_unlock(&file_mutex);
                continue;
            }
            int num_sentences = split_sentences(content, sentences, 100);
            
            // Check sentence index
            if (sentence_idx < 0 || sentence_idx > num_sentences) {
                send(client_sock_fd, "ERROR: Sentence index out of range.\n", 36, 0);
                free(sentences);
                release_sentence_lock(filename_copy, sentence_idx, username_copy);
                pthread_mutex_unlock(&file_mutex);
                continue;
            }
            
            // Create temp file immediately and write initial content
            FILE* temp_file = fopen(temp_filepath, "w");
            if (temp_file == NULL) {
                send(client_sock_fd, "ERROR: Cannot create temp file\n", 31, 0);
                free(sentences);
                release_sentence_lock(filename_copy, sentence_idx, username_copy);
                pthread_mutex_unlock(&file_mutex);
                continue;
            }
            
            // Write initial state to temp file
            for (int i = 0; i < num_sentences; i++) {
                fprintf(temp_file, "%s", sentences[i]);
                if (i < num_sentences - 1) {
                    fprintf(temp_file, " ");
                }
            }
            fflush(temp_file); // Make sure it's written immediately
            
            char log_temp[MAX_BUFFER];
            snprintf(log_temp, sizeof(log_temp), "Created temp file: %s", temp_filepath);
            log_message("INFO", log_temp);
            
            // NOW read lines incrementally and update sentence immediately
            char line_buf[MAX_BUFFER];
            
            while (1) {
                ssize_t n = read(client_sock_fd, line_buf, sizeof(line_buf) - 1);
                if (n <= 0) {
                    // Connection lost - release lock and cleanup
                    fclose(temp_file);
                    unlink(temp_filepath); // Delete temp file
                    free(sentences);
                    release_sentence_lock(filename_copy, sentence_idx, username_copy);
                    pthread_mutex_unlock(&file_mutex);
                    log_message("WARN", "Connection lost during WRITE, lock released, temp file deleted");
                    break;
                }
                
                line_buf[n] = '\0';
                line_buf[strcspn(line_buf, "\n")] = 0;
                
                // Check for ETIRW
                if (strcmp(line_buf, "ETIRW") == 0) {
                    // Close temp file
                    fclose(temp_file);
                    
                    // Calculate final statistics
                    int total_words = 0;
                    int total_chars = 0;
                    
                    for (int i = 0; i < num_sentences; i++) {
                        total_chars += strlen(sentences[i]);
                        
                        // Count words
                        char temp_sent[MAX_BUFFER * 2];
                        strcpy(temp_sent, sentences[i]);
                        char* tok = strtok(temp_sent, " \t\n");
                        while (tok) {
                            total_words++;
                            tok = strtok(NULL, " \t\n");
                        }
                    }
                    
                    // Create backup for UNDO BEFORE renaming temp file
                    char backup_filepath[MAX_BUFFER];
                    snprintf(backup_filepath, sizeof(backup_filepath), "%s/%s.bak", storage_dir, filename_copy);
                    
                    // Copy CURRENT file to backup (preserves previous version)
                    FILE* src = fopen(filepath, "r");
                    FILE* dst = fopen(backup_filepath, "w");
                    if (src && dst) {
                        char buf[MAX_BUFFER];
                        size_t n;
                        while ((n = fread(buf, 1, sizeof(buf), src)) > 0) {
                            fwrite(buf, 1, n, dst);
                        }
                    }
                    if (src) fclose(src);
                    if (dst) fclose(dst);
                    
                    // Atomically rename
                    if (rename(temp_filepath, filepath) == 0) {
                        // Send stats to Name Server
                        int nm_sock = socket(AF_INET, SOCK_STREAM, 0);
                        if (nm_sock >= 0) {
                            struct sockaddr_in nm_addr;
                            memset(&nm_addr, 0, sizeof(nm_addr));
                            nm_addr.sin_family = AF_INET;
                            nm_addr.sin_port = htons(NM_PORT);
                            inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr);
                            
                            if (connect(nm_sock, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) == 0) {
                                char stats_msg[MAX_BUFFER];
                                snprintf(stats_msg, sizeof(stats_msg), 
                                        "UPDATE_STATS %s %d %d %ld\n",
                                        filename_copy, total_words, total_chars, time(NULL));
                                send(nm_sock, stats_msg, strlen(stats_msg), 0);
                            }
                            close(nm_sock);
                        }
                        
                        send(client_sock_fd, "Write Successful!\n", 18, 0);
                        
                        char log_final[MAX_BUFFER];
                        snprintf(log_final, sizeof(log_final), 
                                "Wrote to file: %s (sentence %d) - %d words, %d chars", 
                                filename_copy, sentence_idx, total_words, total_chars);
                        log_message("INFO", log_final);
                    } else {
                        send(client_sock_fd, "ERROR: Failed to finalize write\n", 32, 0);
                    }
                    
                    free(sentences);
                    release_sentence_lock(filename_copy, sentence_idx, username_copy);
                    pthread_mutex_unlock(&file_mutex);
                    break;
                }
                
                // Parse: word_idx words...
                int word_idx = atoi(line_buf);
                char* words_start = line_buf;
                while (*words_start && *words_start != ' ') words_start++;
                if (*words_start) words_start++; // Skip space
                
                if (strlen(words_start) == 0) continue; // Empty line
                
                // Handle sentence insertion if we're beyond current sentences
                if (sentence_idx == num_sentences) {
                    strcpy(sentences[num_sentences], words_start);
                    num_sentences++;
                } else {
                    // Split target sentence into words
                    char (*words)[MAX_BUFFER] = malloc(500 * sizeof(*words));
                    if (!words) continue;
                    
                    int num_words = split_words(sentences[sentence_idx], words, 500);
                    
                    // Insert new words at word_idx
                    char new_sentence[MAX_BUFFER * 2] = {0};
                    
                    // Add words before insertion point
                    for (int i = 0; i < word_idx && i < num_words; i++) {
                        if (i > 0) strcat(new_sentence, " ");
                        strcat(new_sentence, words[i]);
                    }
                    
                    // Add new words
                    if (word_idx > 0 && strlen(new_sentence) > 0) strcat(new_sentence, " ");
                    strcat(new_sentence, words_start);
                    
                    // Add remaining words
                    for (int i = word_idx; i < num_words; i++) {
                        strcat(new_sentence, " ");
                        strcat(new_sentence, words[i]);
                    }
                    
                    // Update sentence
                    strcpy(sentences[sentence_idx], new_sentence);
                    
                    free(words);
                }
                
                // IMMEDIATELY update the temp file with current state
                fseek(temp_file, 0, SEEK_SET);
                ftruncate(fileno(temp_file), 0);
                
                for (int i = 0; i < num_sentences; i++) {
                    fprintf(temp_file, "%s", sentences[i]);
                    if (i < num_sentences - 1) {
                        fprintf(temp_file, " ");
                    }
                }
                fflush(temp_file); // Force write to disk immediately
                
                // Log the incremental update
                char log_inc[MAX_BUFFER];
                snprintf(log_inc, sizeof(log_inc), "Updated temp file incrementally: sentence %d at word %d", sentence_idx, word_idx);
                log_message("DEBUG", log_inc);
            }
            
        } else if (strncmp(buffer, "READ ", 5) == 0) {
            char* filename = buffer + 5;
            handle_read(client_sock_fd, filename);
            
        } else if (strncmp(buffer, "UNDO ", 5) == 0) {
            // Format: UNDO <filename>
            char filename[256];
            sscanf(buffer + 5, "%s", filename);
            
            char filepath[MAX_BUFFER];
            char backup_filepath[MAX_BUFFER];
            snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
            snprintf(backup_filepath, sizeof(backup_filepath), "%s/%s.bak", storage_dir, filename);
            
            pthread_mutex_lock(&file_mutex);
            
            // Check if backup exists
            if (access(backup_filepath, F_OK) != 0) {
                send(client_sock_fd, "ERROR: No previous version to undo\n", 36, 0);
                pthread_mutex_unlock(&file_mutex);
            } else {
                // Restore backup to main file
                if (rename(backup_filepath, filepath) == 0) {
                    send(client_sock_fd, "Undo Successful!\n", 18, 0);
                    
                    char log_buf[MAX_BUFFER];
                    snprintf(log_buf, sizeof(log_buf), "Undo successful for file: %s", filename);
                    log_message("INFO", log_buf);
                } else {
                    send(client_sock_fd, "ERROR: Failed to undo changes\n", 31, 0);
                }
                pthread_mutex_unlock(&file_mutex);
            }
            
        } else if (strncmp(buffer, "STREAM ", 7) == 0) {
            // Format: STREAM <filename>
            char filename[256];
            sscanf(buffer + 7, "%s", filename);
            
            char filepath[MAX_BUFFER];
            snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
            
            pthread_mutex_lock(&file_mutex);
            
            // Check if file exists
            if (access(filepath, F_OK) != 0) {
                send(client_sock_fd, "ERROR: File not found\n", 23, 0);
                pthread_mutex_unlock(&file_mutex);
            } else {
                // Open file for reading
                FILE* file = fopen(filepath, "r");
                if (file == NULL) {
                    send(client_sock_fd, "ERROR: Cannot open file\n", 25, 0);
                    pthread_mutex_unlock(&file_mutex);
                } else {
                    send(client_sock_fd, "STREAM_OK\n", 11, 0);
                    
                    // Read file content
                    char content[MAX_BUFFER * 10] = {0};
                    char temp[MAX_BUFFER];
                    while (fgets(temp, sizeof(temp), file)) {
                        strcat(content, temp);
                    }
                    fclose(file);
                    pthread_mutex_unlock(&file_mutex);
                    
                    // Split into words and send with delay
                    char* token = strtok(content, " \t\n");
                    while (token) {
                        send(client_sock_fd, token, strlen(token), 0);
                        send(client_sock_fd, " ", 1, 0);
                        usleep(100000); // 0.1 second delay
                        token = strtok(NULL, " \t\n");
                    }
                    
                    send(client_sock_fd, "\nEND_OF_STREAM\n", 16, 0);
                    
                    char log_buf[MAX_BUFFER];
                    snprintf(log_buf, sizeof(log_buf), "Streamed file: %s", filename);
                    log_message("INFO", log_buf);
                }
            }
            
        } else if (strncmp(buffer, "DELETE ", 7) == 0) {
            // Format: DELETE <filename>
            char filename[256];
            sscanf(buffer + 7, "%s", filename);
            
            char filepath[MAX_BUFFER];
            char backup_filepath[MAX_BUFFER];
            snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
            snprintf(backup_filepath, sizeof(backup_filepath), "%s/%s.bak", storage_dir, filename);
            
            pthread_mutex_lock(&file_mutex);
            
            // Delete main file
            if (unlink(filepath) == 0) {
                // Also delete backup if exists
                unlink(backup_filepath);
                
                send(client_sock_fd, "DELETE_OK\n", 11, 0);
                
                char log_buf[MAX_BUFFER];
                snprintf(log_buf, sizeof(log_buf), "Deleted file: %s", filename);
                log_message("INFO", log_buf);
            } else {
                send(client_sock_fd, "ERROR: Failed to delete file\n", 30, 0);
            }
            
            pthread_mutex_unlock(&file_mutex);
            
        } else {
            send(client_sock_fd, "ERROR: Unknown command\n", 23, 0);
            log_message("WARN", "Received unknown command from client");
        }
    }
    
    snprintf(log_buf, sizeof(log_buf), "Client %s:%d disconnected", client_ip, ntohs(client_addr.sin_port));
    log_message("INFO", log_buf);
    
    // Release all locks held by this socket (Ctrl+C cleanup)
    release_all_locks_for_socket(client_sock_fd);
    
    close(client_sock_fd);
    return NULL;
}

// Connects to the Name Server and registers this SS
void register_with_name_server(int ss_port) {
    int nm_sock_fd; // Socket *for connecting to* the NM
    struct sockaddr_in nm_addr;

    // --- 1. Create Socket (to talk to NM) ---
    nm_sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (nm_sock_fd < 0) {
        log_message("ERROR", "Could not create socket to connect to NM");
        return;
    }

    // --- 2. Set NM Address ---
    memset(&nm_addr, 0, sizeof(nm_addr));
    nm_addr.sin_family = AF_INET;
    nm_addr.sin_port = htons(NM_PORT);
    // `inet_pton` = "Presentation to Network"
    // Converts the IP string "127.0.0.1" into binary form
    if (inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr) <= 0) {
        log_message("ERROR", "Invalid NM IP address");
        close(nm_sock_fd);
        return;
    }

    // --- 3. Connect to NM ---
    // `connect()` is a "blocking" call that attempts
    // to establish a TCP connection to the server.
    if (connect(nm_sock_fd, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        log_message("ERROR", "Could not connect to Name Server");
        close(nm_sock_fd);
        return;
    }

    char log_buf[MAX_BUFFER];
    sprintf(log_buf, "Connected to Name Server, registering port %d", ss_port);
    log_message("INFO", log_buf);

    // --- 4. Initialize storage and scan for existing files ---
    char file_list[MAX_BUFFER * 2] = {0};
    init_storage(file_list, sizeof(file_list));

    // --- 5. Send Registration Message ---
    // Format: "REGISTER_SS <port> <file1,file2,...>"
    char reg_msg[MAX_BUFFER * 3];
    if (strlen(file_list) > 0) {
        snprintf(reg_msg, sizeof(reg_msg), "REGISTER_SS %d %s\n", ss_port, file_list);
    } else {
        snprintf(reg_msg, sizeof(reg_msg), "REGISTER_SS %d\n", ss_port);
    }
    
    send(nm_sock_fd, reg_msg, strlen(reg_msg), 0);

    // --- 5. Wait for ACK from NM ---
    char buffer[MAX_BUFFER] = {0};
    ssize_t bytes_read = read(nm_sock_fd, buffer, sizeof(buffer) - 1);
    
    if (bytes_read > 0) {
        buffer[bytes_read] = '\0';
        if (strncmp(buffer, "SS_REG_OK", 9) == 0) {
            log_message("INFO", "Successfully registered with Name Server.");
        } else {
            buffer[strcspn(buffer, "\n")] = 0; // Clean up for logging
            sprintf(log_buf, "Failed to register with NM: %s", buffer);
            log_message("ERROR", log_buf);
        }
    } else {
        log_message("ERROR", "Name Server did not respond to registration.");
    }

    // We're done talking to the NM for now.
    close(nm_sock_fd);
}

// If storage server needs to parse responses from name server:
void parse_name_server_response(char* response) {
    // Parse simple line-by-line format
    char* line = strtok(response, "\n");
    
    while (line != NULL) {
        // Skip empty lines
        if (strlen(line) > 0) {
            // Process line based on prefix
            if (strncmp(line, "---> ", 5) == 0) {
                // This is a list item (user or file)
                char* item __attribute__((unused)) = line + 5;
                // Process item...
            }
        }
        line = strtok(NULL, "\n");
    }
}

int main(int argc, char *argv[]) {
    // Fulfills "numbered via cli"
    if (argc != 2) {
        fprintf(stderr, "Usage: %s <port_number>\n", argv[0]);
        exit(EXIT_FAILURE);
    }
    int ss_port = atoi(argv[1]);
    if (ss_port <= 1024) {
        log_message("ERROR", "Port must be > 1024");
        exit(EXIT_FAILURE);
    }

    // Set storage directory based on port (each SS has its own directory)
    snprintf(storage_dir, sizeof(storage_dir), "./ss_storage_%d", ss_port);

    signal(SIGINT, handle_sigint);

    // --- 1. Register with Name Server ---
    // This SS acts as a *client* to the Name Server
    register_with_name_server(ss_port);

    // --- 2. Start this SS's *own* server ---
    // Now, this SS becomes a *server* itself,
    // listening for connections (from clients, for file R/W)
    struct sockaddr_in ss_addr, client_addr;
    socklen_t client_addr_len = sizeof(client_addr);

    // Create *this server's* listening socket
    server_sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_sock_fd < 0) {
        log_message("ERROR", "SS could not create its own socket");
        exit(EXIT_FAILURE);
    }
    
    int opt = 1;
    setsockopt(server_sock_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // --- 3. Bind to *its own* port ---
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_addr.s_addr = INADDR_ANY; // Listen on all interfaces
    ss_addr.sin_port = htons(ss_port); // Use the port from CLI

    if (bind(server_sock_fd, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
        log_message("ERROR", "SS Bind failed");
        exit(EXIT_FAILURE);
    }

    // --- 4. Listen on *its own* port ---
    if (listen(server_sock_fd, MAX_CONNECTIONS) < 0) {
        log_message("ERROR", "SS Listen failed");
        exit(EXIT_FAILURE);
    }

    char log_buf[100];
    sprintf(log_buf, "Storage Server listening on port %d", ss_port);
    log_message("INFO", log_buf);

    // --- 5. Accept connections ---
    // This loop waits for clients to connect *to this SS*
    // to read or write file data.
    while (server_running) {
        int* client_sock_fd_ptr = malloc(sizeof(int));
        if (!client_sock_fd_ptr) {
            log_message("ERROR", "Failed to allocate memory for client socket");
            continue;
        }

        *client_sock_fd_ptr = accept(server_sock_fd, (struct sockaddr*)&client_addr, &client_addr_len);
        if (*client_sock_fd_ptr < 0) {
            if (server_running) log_message("ERROR", "SS Accept failed");
            free(client_sock_fd_ptr);
            continue;
        }
        
        log_message("INFO", "SS accepted new connection");
        
        // Handle connection in a new thread
        pthread_t thread_id;
        if (pthread_create(&thread_id, NULL, handle_client_connection, (void*)client_sock_fd_ptr) != 0) {
            log_message("ERROR", "Failed to create thread");
            close(*client_sock_fd_ptr);
            free(client_sock_fd_ptr);
        } else {
            pthread_detach(thread_id);
        }
    }

    log_message("INFO", "Storage Server shutdown complete.");
    return 0;
}
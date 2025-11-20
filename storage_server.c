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
#include <sys/time.h>
#include <dirent.h>
#include <time.h>
#include <fcntl.h>
#include <limits.h>
#include <errno.h>

#include "logger.h"
#include "error_codes.h"

// The NM's address is hardcoded, as per project spec
// Default values - can be overridden by environment variables or command line
#define DEFAULT_NM_IP "127.0.0.1"
#define DEFAULT_NM_PORT 8080

// Global variables for configurable connection
char NM_IP[256] = DEFAULT_NM_IP;
int NM_PORT = DEFAULT_NM_PORT;
#define MAX_CONNECTIONS 10
#define MAX_BUFFER 1024

volatile sig_atomic_t server_running = 1;
int server_sock_fd; // This SS's *own* listening socket
pthread_mutex_t file_mutex = PTHREAD_MUTEX_INITIALIZER;
char storage_dir[256]; // Dynamic storage directory based on port
int self_port = 0;

// Sentence lock structure
typedef struct {
    char filename[256];
    int sentence_idx;
    char username[100];
    int sock_fd;
    time_t lock_time;
    char original_sentence[MAX_BUFFER * 2]; // Store original sentence content for content-based matching
} SentenceLock;

// File-level write lock (prevents concurrent writes to same file)
typedef struct {
    char filename[256];
    char username[100];
    int sock_fd;
    time_t lock_time;
} FileWriteLock;

#define MAX_LOCKS 100
#define MAX_FILE_LOCKS 100
SentenceLock active_locks[MAX_LOCKS];
int num_locks = 0;
pthread_mutex_t locks_mutex = PTHREAD_MUTEX_INITIALIZER;

FileWriteLock active_file_locks[MAX_FILE_LOCKS];
int num_file_locks = 0;
pthread_mutex_t file_locks_mutex = PTHREAD_MUTEX_INITIALIZER;

// Checkpoint directory name inside storage_dir
#define CHECKPOINTS_DIR ".checkpoints"

// Ensure directory hierarchy exists for a given absolute or relative path
static void ensure_dirs(const char *fullpath) {
    char tmp[PATH_MAX];
    strncpy(tmp, fullpath, sizeof(tmp)-1);
    tmp[sizeof(tmp)-1] = '\0';
    size_t len = strlen(tmp);
    if (len == 0) return;
    // Remove trailing slash if any
    if (tmp[len-1] == '/') tmp[len-1] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
}

// Sanitize a tag to avoid path traversal
static void sanitize_tag(char *tag) {
    for (char *p = tag; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p == ' ') *p = '_';
    }
}

// Forward declarations
int split_sentences(const char* text, char sentences[][MAX_BUFFER * 2], int max_sentences);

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
    
    // Read file and snapshot the original sentence content
    char original_content[MAX_BUFFER * 2] = {0};
    char filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    
    FILE* file = fopen(filepath, "r");
    if (file) {
        char content[MAX_BUFFER * 10] = {0};
        char temp[MAX_BUFFER];
        while (fgets(temp, sizeof(temp), file)) {
            strcat(content, temp);
        }
        fclose(file);
        
        // Remove trailing spaces
        int len = strlen(content);
        while (len > 0 && content[len-1] == ' ') {
            content[--len] = '\0';
        }
        
        // Split into sentences to get original content
        char (*sentences)[MAX_BUFFER * 2] = malloc(100 * sizeof(*sentences));
        if (sentences) {
            int num_sentences = split_sentences(content, sentences, 100);
            if (sentence_idx >= 0 && sentence_idx < num_sentences) {
                strncpy(original_content, sentences[sentence_idx], sizeof(original_content) - 1);
            }
            free(sentences);
        }
    }
    
    // Acquire lock
    if (num_locks < MAX_LOCKS) {
        strcpy(active_locks[num_locks].filename, filename);
        active_locks[num_locks].sentence_idx = sentence_idx;
        strcpy(active_locks[num_locks].username, username);
        active_locks[num_locks].sock_fd = sock_fd;
        active_locks[num_locks].lock_time = time(NULL);
        strncpy(active_locks[num_locks].original_sentence, original_content, sizeof(active_locks[num_locks].original_sentence) - 1);
        active_locks[num_locks].original_sentence[sizeof(active_locks[num_locks].original_sentence) - 1] = '\0';
        num_locks++;
    }
    
    pthread_mutex_unlock(&locks_mutex);
    return 1; // Lock acquired
}

// Get original sentence content for a lock (for content-based matching during merge)
int get_original_sentence_for_lock(const char* filename, int sentence_idx, const char* username, char* out_buffer, size_t buffer_size) {
    pthread_mutex_lock(&locks_mutex);
    
    for (int i = 0; i < num_locks; i++) {
        if (strcmp(active_locks[i].filename, filename) == 0 && 
            active_locks[i].sentence_idx == sentence_idx &&
            strcmp(active_locks[i].username, username) == 0) {
            strncpy(out_buffer, active_locks[i].original_sentence, buffer_size - 1);
            out_buffer[buffer_size - 1] = '\0';
            pthread_mutex_unlock(&locks_mutex);
            return 1; // Found
        }
    }
    
    pthread_mutex_unlock(&locks_mutex);
    return 0; // Not found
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
    
    // Also release file-level write locks
    pthread_mutex_lock(&file_locks_mutex);
    i = 0;
    while (i < num_file_locks) {
        if (active_file_locks[i].sock_fd == sock_fd) {
            for (int j = i; j < num_file_locks - 1; j++) {
                active_file_locks[j] = active_file_locks[j + 1];
            }
            num_file_locks--;
        } else {
            i++;
        }
    }
    pthread_mutex_unlock(&file_locks_mutex);
}

// Acquire file-level write lock (prevents concurrent writes to same file)
int acquire_file_write_lock(const char* filename, const char* username, int sock_fd) {
    pthread_mutex_lock(&file_locks_mutex);
    
    // Check if file is already locked for writing by someone else
    for (int i = 0; i < num_file_locks; i++) {
        if (strcmp(active_file_locks[i].filename, filename) == 0 &&
            strcmp(active_file_locks[i].username, username) != 0) {
            pthread_mutex_unlock(&file_locks_mutex);
            return 0; // Lock failed - someone else is writing
        }
    }
    
    // Acquire lock
    if (num_file_locks < MAX_FILE_LOCKS) {
        strcpy(active_file_locks[num_file_locks].filename, filename);
        strcpy(active_file_locks[num_file_locks].username, username);
        active_file_locks[num_file_locks].sock_fd = sock_fd;
        active_file_locks[num_file_locks].lock_time = time(NULL);
        num_file_locks++;
    }
    
    pthread_mutex_unlock(&file_locks_mutex);
    return 1; // Lock acquired
}

// Release file-level write lock
void release_file_write_lock(const char* filename, const char* username) {
    pthread_mutex_lock(&file_locks_mutex);
    
    for (int i = 0; i < num_file_locks; i++) {
        if (strcmp(active_file_locks[i].filename, filename) == 0 &&
            strcmp(active_file_locks[i].username, username) == 0) {
            // Shift remaining locks down
            for (int j = i; j < num_file_locks - 1; j++) {
                active_file_locks[j] = active_file_locks[j + 1];
            }
            num_file_locks--;
            break;
        }
    }
    
    pthread_mutex_unlock(&file_locks_mutex);
}

// Check if file has any active write operations (for resource contention check)
int has_active_write_operations(const char* filename) {
    pthread_mutex_lock(&file_locks_mutex);
    
    for (int i = 0; i < num_file_locks; i++) {
        if (strcmp(active_file_locks[i].filename, filename) == 0) {
            pthread_mutex_unlock(&file_locks_mutex);
            return 1; // File has active write operation
        }
    }
    
    pthread_mutex_unlock(&file_locks_mutex);
    
    // Also check for sentence-level locks
    pthread_mutex_lock(&locks_mutex);
    for (int i = 0; i < num_locks; i++) {
        if (strcmp(active_locks[i].filename, filename) == 0) {
            pthread_mutex_unlock(&locks_mutex);
            return 1; // File has active sentence lock
        }
    }
    pthread_mutex_unlock(&locks_mutex);
    
    return 0; // No active operations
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
        send_error(sock_fd, ERR_FILE_ALREADY_EXISTS, filename);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Create empty file (no metadata header)
    FILE* file = fopen(filepath, "w");
    if (file == NULL) {
        send_error(sock_fd, ERR_FILE_WRITE_ERROR, "Cannot create file on storage server");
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
// NOTE: Newlines are NOT treated as sentence delimiters anymore.
// This preserves newlines inside sentences so they are kept after writes.
int split_sentences(const char* text, char sentences[][MAX_BUFFER * 2], int max_sentences) {
    int count = 0;
    const char* ptr = text;
    char current[MAX_BUFFER * 2] = {0};
    int pos = 0;
    
    while (*ptr && count < max_sentences) {
        current[pos++] = *ptr;
        
        // Check for sentence delimiters (do NOT treat '\n' as a delimiter)
        if (*ptr == '.' || *ptr == '!' || *ptr == '?') {
            char delimiter = *ptr; // Store the delimiter type
            
            // Skip trailing spaces
            ptr++;
            while (*ptr == ' ') {
                current[pos++] = *ptr++;
            }
            current[pos] = '\0';
            
            // Trim leading/trailing spaces (preserve newlines inside/around sentences)
            char* start = current;
            while (*start == ' ') start++;

            // Remove trailing spaces (do not strip '\n')
            char* end = start + strlen(start) - 1;
            while (end >= start && (*end == ' ')) {
                *end = '\0';
                end--;
            }
            
            if (strlen(start) > 0) {
                strcpy(sentences[count], start);
                // Append delimiter AFTER the content (to preserve it)
                // But only if it's not already there
                int len = strlen(sentences[count]);
                if (len > 0 && sentences[count][len-1] != delimiter) {
                    sentences[count][len] = delimiter;
                    sentences[count][len + 1] = '\0';
                }
                count++;
            }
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

        // Remove trailing spaces only (preserve newlines)
        char* end = start + strlen(start) - 1;
        while (end >= start && (*end == ' ')) {
            *end = '\0';
            end--;
        }
        
        if (strlen(start) > 0) {
            strcpy(sentences[count], start);
            count++;
        }
    }
    
    return count;
}

// Check if sentence is complete (ends with delimiter)
int is_sentence_complete(const char* sentence) {
    int len = strlen(sentence);
    if (len == 0) return 0;
    
    // Trim trailing spaces
    while (len > 0 && (sentence[len-1] == ' ')) {
        len--;
    }
    
    if (len == 0) return 0;
    
    char last_char = sentence[len-1];
    return (last_char == '.' || last_char == '!' || last_char == '?');
}

// Split sentence into words, preserving newlines as separate tokens
int split_words(const char* sentence, char words[][MAX_BUFFER], int max_words) {
    int count = 0;
    char temp[MAX_BUFFER * 2];
    strncpy(temp, sentence, sizeof(temp) - 1);
    temp[sizeof(temp) - 1] = '\0';
    
    // Manual tokenization to preserve newlines
    int i = 0;
    int len = strlen(temp);
    
    while (i < len && count < max_words) {
        // Skip spaces and tabs (but not newlines)
        while (i < len && (temp[i] == ' ' || temp[i] == '\t')) {
            i++;
        }
        
        if (i >= len) break;
        
        // If we hit a newline, add it as a separate word token
        if (temp[i] == '\n') {
            strcpy(words[count], "\n");
            count++;
            i++;
            continue;
        }
        
        // Extract word until space, tab, or newline
        int word_start = i;
        while (i < len && temp[i] != ' ' && temp[i] != '\t' && temp[i] != '\n') {
            i++;
        }
        
        int word_len = i - word_start;
        if (word_len > 0) {
            strncpy(words[count], temp + word_start, word_len);
            words[count][word_len] = '\0';
            count++;
        }
    }
    
    return count;
}

// Check if a word ends with a sentence delimiter
int word_has_delimiter(const char* word) {
    int len = strlen(word);
    if (len == 0) return 0;
    char last = word[len - 1];
    return (last == '.' || last == '!' || last == '?');
}

// Handle interactive WRITE with incremental updates (reads lines until ETIRW)
void handle_write_interactive(int client_sock_fd, const char* filename, int sentence_idx, const char* username) {
    char filepath[MAX_BUFFER];
    char temp_filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    // Use sentence-specific temp file to allow concurrent writes to different sentences
    snprintf(temp_filepath, sizeof(temp_filepath), "%s/%s.tmp.sent%d", storage_dir, filename, sentence_idx);
    
    // Read current file content and prepare for incremental writes
    pthread_mutex_lock(&file_mutex);
    
    // Check if file exists
    if (access(filepath, F_OK) != 0) {
        send(client_sock_fd, "ERROR: File not found\n", 22, 0);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    // Read current content
    FILE* file = fopen(filepath, "r");
    if (file == NULL) {
        send(client_sock_fd, "ERROR: Cannot open file\n", 24, 0);
        release_sentence_lock(filename, sentence_idx, username);
        pthread_mutex_unlock(&file_mutex);
        return;
    }
    
    char content[MAX_BUFFER * 10] = {0};
    char temp[MAX_BUFFER];
    while (fgets(temp, sizeof(temp), file)) {
        strcat(content, temp);
    }
    fclose(file);
    
    // Unlock mutex - we've read the file, now work on .tmp file without blocking reads
    pthread_mutex_unlock(&file_mutex);
    
    // Remove trailing spaces only (preserve trailing newlines so they survive writes)
    int len = strlen(content);
    while (len > 0 && (content[len-1] == ' ')) {
        content[--len] = '\0';
    }
    
    // Split into sentences
    char (*sentences)[MAX_BUFFER * 2] = malloc(100 * sizeof(*sentences));
    if (sentences == NULL) {
        send(client_sock_fd, "ERROR: Memory allocation failed\n", 32, 0);
        release_sentence_lock(filename, sentence_idx, username);
        return;
    }
    int num_sentences = split_sentences(content, sentences, 100);
    
    // Sentence bounds already checked before lock acquisition - this is just a safety check
    if (sentence_idx < 0 || sentence_idx > num_sentences) {
        send(client_sock_fd, "ERROR: Sentence index validation failed\n", 41, 0);
        free(sentences);
        release_sentence_lock(filename, sentence_idx, username);
        return;
    }
    
    // Create temp file immediately and write initial content
    FILE* temp_file = fopen(temp_filepath, "w");
    if (temp_file == NULL) {
        send(client_sock_fd, "ERROR: Cannot create temp file\n", 31, 0);
        free(sentences);
        release_sentence_lock(filename, sentence_idx, username);
        return;
    }
    
    // Write initial state to temp file
    for (int i = 0; i < num_sentences; i++) {
        fprintf(temp_file, "%s", sentences[i]);
        // Don't add extra space - delimiter is already in sentence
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
            release_sentence_lock(filename, sentence_idx, username);
            log_message("WARN", "Connection lost during WRITE, lock released, temp file deleted");
            return;
        }
        
        line_buf[n] = '\0';
        line_buf[strcspn(line_buf, "\n")] = 0;
        
        // Check for ETIRW
        if (strcmp(line_buf, "ETIRW") == 0) {
            // Flush and sync temp file before closing
            fflush(temp_file);
            int temp_fd = fileno(temp_file);
            if (temp_fd >= 0) {
                fsync(temp_fd); // Force write to disk
            }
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
            // Re-acquire mutex for the final rename operation
            pthread_mutex_lock(&file_mutex);
            
            // CRITICAL: Re-read current file to merge concurrent changes
            // Another user might have updated different sentences while we were editing
            FILE* current_file = fopen(filepath, "r");
            if (current_file) {
                char current_content[MAX_BUFFER * 10] = {0};
                char temp_line[MAX_BUFFER];
                while (fgets(temp_line, sizeof(temp_line), current_file)) {
                    strcat(current_content, temp_line);
                }
                fclose(current_file);
                
                // Only merge if current file has content (not empty/new file)
                if (strlen(current_content) > 0) {
                    // Remove trailing spaces (preserve newlines)
                    int current_len = strlen(current_content);
                    while (current_len > 0 && current_content[current_len-1] == ' ') {
                        current_content[--current_len] = '\0';
                    }
                    
                    // Split current file into sentences
                    char (*current_sentences)[MAX_BUFFER * 2] = malloc(100 * sizeof(*current_sentences));
                    if (current_sentences) {
                        int current_num = split_sentences(current_content, current_sentences, 100);
                        
                        // Only merge if there are sentences to merge
                        if (current_num > 0) {
                            // Get original sentence content from lock for content-based matching
                            char original_sentence[MAX_BUFFER * 2] = {0};
                            int found_original = get_original_sentence_for_lock(filename, sentence_idx, username, original_sentence, sizeof(original_sentence));
                            
                            // CONTENT-BASED MERGE: Find which sentence in current file matches our original
                            int target_sentence_idx = -1;
                            if (found_original && strlen(original_sentence) > 0) {
                                // Search for matching sentence by content
                                for (int i = 0; i < current_num; i++) {
                                    if (strcmp(current_sentences[i], original_sentence) == 0) {
                                        target_sentence_idx = i;
                                        break;
                                    }
                                }
                            } else {
                                // Fallback to index-based if no original content (shouldn't happen)
                                target_sentence_idx = sentence_idx;
                            }
                            
                            if (target_sentence_idx >= 0 && target_sentence_idx < current_num && sentence_idx < num_sentences) {
                                // Found the original sentence - replace it with our edited version
                                strcpy(current_sentences[target_sentence_idx], sentences[sentence_idx]);
                            } else if (sentence_idx < num_sentences) {
                                // Our sentence is new (original not found), append it
                                strcpy(current_sentences[current_num++], sentences[sentence_idx]);
                            }
                            
                            // Write merged content back to temp file
                            FILE* merged_temp = fopen(temp_filepath, "w");
                            if (merged_temp) {
                                for (int i = 0; i < current_num; i++) {
                                    fprintf(merged_temp, "%s", current_sentences[i]);
                                }
                                fflush(merged_temp);
                                int merged_fd = fileno(merged_temp);
                                if (merged_fd >= 0) fsync(merged_fd);
                                fclose(merged_temp);
                            }
                        }
                        
                        free(current_sentences);
                    }
                }
            }
            
            // If no merge needed (file was empty or unchanged), temp file already has correct content
            
            char backup_filepath[MAX_BUFFER];
            snprintf(backup_filepath, sizeof(backup_filepath), "%s/%s.bak", storage_dir, filename);
            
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
                // Sync directory to persist rename
                char dir_path[MAX_BUFFER];
                strncpy(dir_path, filepath, sizeof(dir_path) - 1);
                dir_path[sizeof(dir_path) - 1] = '\0';
                char* last_slash = strrchr(dir_path, '/');
                if (last_slash) {
                    *last_slash = '\0';
                    int dir_fd = open(dir_path, O_RDONLY);
                    if (dir_fd >= 0) {
                        fsync(dir_fd);
                        close(dir_fd);
                    }
                }
                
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
                                filename, total_words, total_chars, time(NULL));
                        send(nm_sock, stats_msg, strlen(stats_msg), 0);
                    }
                    close(nm_sock);
                }
                
                send(client_sock_fd, "Write Successful!\n", 18, 0);
                
                char log_final[MAX_BUFFER];
                snprintf(log_final, sizeof(log_final), 
                        "Wrote to file: %s (sentence %d) - %d words, %d chars", 
                        filename, sentence_idx, total_words, total_chars);
                log_message("INFO", log_final);
            } else {
                send(client_sock_fd, "ERROR: Failed to finalize write\n", 32, 0);
            }
            
            free(sentences);
            release_sentence_lock(filename, sentence_idx, username);
            pthread_mutex_unlock(&file_mutex);
            return;
        }
        
        // Parse: word_idx words...
        int word_idx = atoi(line_buf);
        char* words_start = line_buf;
        while (*words_start && *words_start != ' ') words_start++;
        if (*words_start) words_start++; // Skip space
        
        if (strlen(words_start) == 0) continue; // Empty line
        
        // Handle sentence insertion if we're beyond current sentences
        if (sentence_idx == num_sentences) {
            // Process words_start for newlines BEFORE adding as new sentence
            char final_words[MAX_BUFFER];
            int src_idx = 0, dst_idx = 0;
            int skip_next_spaces = 0;
            
            // DEBUG: Log what we're receiving
            char debug_log[MAX_BUFFER * 2];
            snprintf(debug_log, sizeof(debug_log), "Processing input (len=%d): ", (int)strlen(words_start));
            for (int i = 0; i < (int)strlen(words_start) && i < 50; i++) {
                char hex[10];
                snprintf(hex, sizeof(hex), "%02x ", (unsigned char)words_start[i]);
                strcat(debug_log, hex);
            }
            log_message("DEBUG", debug_log);
            
            while (words_start[src_idx]) {
                // Check for \\n (escaped backslash-n) - this means user wants literal \n in output
                if (words_start[src_idx] == '\\' && words_start[src_idx + 1] == '\\' && 
                    words_start[src_idx + 2] == 'n') {
                    // User typed \\n - they want a literal backslash followed by n
                    final_words[dst_idx++] = '\\';
                    final_words[dst_idx++] = 'n';
                    src_idx += 3;
                } else if (words_start[src_idx] == '\\' && words_start[src_idx + 1] == 'n') {
                    // Found literal \n - replace with actual newline
                    final_words[dst_idx++] = '\n';
                    src_idx += 2;
                    skip_next_spaces = 1; // Skip leading spaces after newline
                    log_message("DEBUG", "Converted \\n to newline");
                } else if (skip_next_spaces && words_start[src_idx] == ' ') {
                    // Skip leading spaces after a newline
                    src_idx++;
                } else {
                    if (words_start[src_idx] != ' ') {
                        skip_next_spaces = 0;
                    }
                    final_words[dst_idx++] = words_start[src_idx++];
                }
            }
            final_words[dst_idx] = '\0';
            
            snprintf(debug_log, sizeof(debug_log), "Final processed sentence (len=%d)", (int)strlen(final_words));
            log_message("DEBUG", debug_log);
            
            strcpy(sentences[num_sentences], final_words);
            num_sentences++;
        } else {
            // Split target sentence into words
            char (*words)[MAX_BUFFER] = malloc(500 * sizeof(*words));
            if (!words) continue;
            
            int num_words = split_words(sentences[sentence_idx], words, 500);
            
            // Check if last word has delimiter (sentence is complete)
            int has_delimiter = (num_words > 0 && word_has_delimiter(words[num_words - 1]));
            
            // Word index bounds check (0-indexed)
            // word_idx represents WHERE to insert (position before which to insert)
            // Valid range: 0 to num_words (inclusive)
            //   - word_idx=0 means insert at beginning (before word 0)
            //   - word_idx=num_words means insert at end (after last word)
            // Special case: if sentence is complete, word_idx=num_words means insert before delimiter
            int max_valid_idx = num_words;
            
            if (word_idx < 0 || word_idx > max_valid_idx) {
                char error_msg[MAX_BUFFER];
                if (has_delimiter) {
                    snprintf(error_msg, sizeof(error_msg), 
                            "ERROR: Word index %d out of range. Sentence has %d words (complete). Valid range: 0-%d\n", 
                            word_idx, num_words, max_valid_idx);
                } else {
                    snprintf(error_msg, sizeof(error_msg), 
                            "ERROR: Word index %d out of range. Sentence has %d words (incomplete). Valid range: 0-%d\n", 
                            word_idx, num_words, max_valid_idx);
                }
                send(client_sock_fd, error_msg, strlen(error_msg), 0);
                free(words);
                continue; // Skip this write, but keep connection alive
            }
            
            // Insert new words at word_idx
            char new_sentence[MAX_BUFFER * 2] = {0};
            
            // Special case: inserting at end of sentence with delimiter
            // Should insert BEFORE the delimiter, not after
            // e.g., "hi Im a boy." + "aaaa" at index 4 → "hi Im a boy aaaa."
            if (has_delimiter && word_idx == num_words) {
                // Add all words, but remove delimiter from last word temporarily
                for (int i = 0; i < num_words; i++) {
                    // Add space before word if needed (not before newlines, not at start)
                    if (i > 0 && strcmp(words[i], "\n") != 0 && strcmp(words[i-1], "\n") != 0) {
                        strcat(new_sentence, " ");
                    }
                    
                    if (i == num_words - 1) {
                        // Last word - remove delimiter
                        char temp_word[MAX_BUFFER];
                        strcpy(temp_word, words[i]);
                        int len = strlen(temp_word);
                        if (len > 0 && (temp_word[len-1] == '.' || temp_word[len-1] == '!' || temp_word[len-1] == '?')) {
                            temp_word[len-1] = '\0'; // Remove delimiter
                        }
                        strcat(new_sentence, temp_word);
                    } else {
                        strcat(new_sentence, words[i]);
                    }
                }
                
                // Add space before new words (unless last word was a newline)
                if (num_words > 0 && strcmp(words[num_words-1], "\n") != 0) {
                    strcat(new_sentence, " ");
                }
            } else {
                // Normal insertion at word_idx
                // Add words before insertion point
                for (int i = 0; i < word_idx && i < num_words; i++) {
                    // Add space before word if needed (not before newlines, not at start)
                    if (i > 0 && strcmp(words[i], "\n") != 0 && strcmp(words[i-1], "\n") != 0) {
                        strcat(new_sentence, " ");
                    }
                    strcat(new_sentence, words[i]);
                }
                
                // Add space before new words if needed
                if (word_idx > 0 && strlen(new_sentence) > 0) {
                    // Add space unless:
                    // - previous word was a newline (text after newline shouldn't have leading space)
                    int add_space = 1;
                    if (word_idx > 0 && strcmp(words[word_idx-1], "\n") == 0) {
                        add_space = 0; // Previous word is newline - no space after newline
                    }
                    if (add_space) {
                        strcat(new_sentence, " ");
                    }
                }
            }
            
            // Process words_start for newlines
            char final_words[MAX_BUFFER];
            int src_idx = 0, dst_idx = 0;
            int skip_next_spaces = 0;
            
            while (words_start[src_idx]) {
                // Check for \\n (escaped backslash-n) - this means user wants literal \n in output
                if (words_start[src_idx] == '\\' && words_start[src_idx + 1] == '\\' && 
                    words_start[src_idx + 2] == 'n') {
                    // User typed \\n - they want a literal backslash followed by n
                    final_words[dst_idx++] = '\\';
                    final_words[dst_idx++] = 'n';
                    src_idx += 3;
                } else if (words_start[src_idx] == '\\' && words_start[src_idx + 1] == 'n') {
                    // Found literal \n - replace with actual newline
                    final_words[dst_idx++] = '\n';
                    src_idx += 2;
                    skip_next_spaces = 1; // Skip leading spaces after newline
                } else if (skip_next_spaces && words_start[src_idx] == ' ') {
                    // Skip leading spaces after a newline
                    src_idx++;
                } else {
                    if (words_start[src_idx] != ' ') {
                        skip_next_spaces = 0;
                    }
                    final_words[dst_idx++] = words_start[src_idx++];
                }
            }
            final_words[dst_idx] = '\0';
            
            strcat(new_sentence, final_words);
            
            // Add remaining words (only if not inserting before delimiter)
            if (!has_delimiter || word_idx != num_words) {
                for (int i = word_idx; i < num_words; i++) {
                    // DEBUG: Log what word we're adding
                    char word_debug[MAX_BUFFER];
                    if (strcmp(words[i], "\n") == 0) {
                        snprintf(word_debug, sizeof(word_debug), "Adding word[%d]: <newline>", i);
                    } else {
                        snprintf(word_debug, sizeof(word_debug), "Adding word[%d]: '%s'", i, words[i]);
                    }
                    log_message("DEBUG", word_debug);
                    
                    // Add space before word if needed (not before newlines, not if previous was newline)
                    int need_space = 1;
                    if (strcmp(words[i], "\n") == 0) {
                        need_space = 0; // Never add space before newline
                    } else if (i > 0 && strcmp(words[i-1], "\n") == 0) {
                        need_space = 0; // Don't add space after newline
                    } else if (i == word_idx && strlen(final_words) > 0 && final_words[strlen(final_words)-1] == '\n') {
                        need_space = 0; // Don't add space if new words ended with newline
                    }
                    
                    if (need_space) {
                        strcat(new_sentence, " ");
                    }
                    strcat(new_sentence, words[i]);
                }
            } else {
                // Just add the delimiter character at the end
                char delimiter_char = words[num_words - 1][strlen(words[num_words - 1]) - 1];
                char delim_str[2] = {delimiter_char, '\0'};
                strcat(new_sentence, delim_str);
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
            // Don't add extra space - delimiter is already in sentence
        }
        fflush(temp_file); // Force write to disk immediately
        
        // Log the incremental update
        char log_inc[MAX_BUFFER];
        snprintf(log_inc, sizeof(log_inc), "Updated temp file incrementally: sentence %d at word %d", sentence_idx, word_idx);
        log_message("DEBUG", log_inc);
    }
}

// Handle READ command
void handle_read(int sock_fd, const char* filename) {
    char filepath[MAX_BUFFER];
    snprintf(filepath, sizeof(filepath), "%s/%s", storage_dir, filename);
    
    // No mutex needed - reads are safe during writes (writes use .tmp file)
    
    // Check if file exists
    if (access(filepath, F_OK) != 0) {
        send(sock_fd, "ERROR: File not found\n", 22, 0);
        return;
    }
    
    // Open file for reading
    FILE* file = fopen(filepath, "r");
    if (file == NULL) {
        send(sock_fd, "ERROR: Cannot open file\n", 24, 0);
        return;
    }
    
    // Send file content directly (no metadata to skip)
    send(sock_fd, "READ_OK\n", 8, 0);
    
    // Use larger buffer for reading large files
    char buffer[8192];
    size_t bytes_read;
    while ((bytes_read = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        // Send raw bytes without null termination to preserve binary data
        size_t sent = 0;
        while (sent < bytes_read) {
            ssize_t n = send(sock_fd, buffer + sent, bytes_read - sent, 0);
            if (n <= 0) break;
            sent += (size_t)n;
        }
    }
    
    send(sock_fd, "\nEND_OF_FILE\n", 13, 0);
    
    fclose(file);
    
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
        if (strncmp(buffer, "CHECK_LOCK ", 11) == 0) {
            // CHECK_LOCK <filename> - Check if file has active write operations
            char* filename = buffer + 11;
            filename[strcspn(filename, "\n")] = 0;
            
            if (has_active_write_operations(filename)) {
                send(client_sock_fd, "LOCKED\n", 7, 0);
                snprintf(log_buf, sizeof(log_buf), 
                        "Lock check: File '%s' has active write operations", filename);
                log_message("DEBUG", log_buf);
            } else {
                send(client_sock_fd, "UNLOCKED\n", 9, 0);
            }
            
        } else if (strncmp(buffer, "CREATE ", 7) == 0) {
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
            
            // EARLY BOUNDS CHECK: Check sentence bounds BEFORE acquiring lock
            char filepath_check[MAX_BUFFER];
            snprintf(filepath_check, sizeof(filepath_check), "%s/%s", storage_dir, filename_copy);
            
            // Check if file exists first
            if (access(filepath_check, F_OK) != 0) {
                send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                continue;
            }
            
            // Read file to check sentence count
            FILE* check_file = fopen(filepath_check, "r");
            if (check_file) {
                char content_check[MAX_BUFFER * 10] = {0};
                char temp_check[MAX_BUFFER];
                while (fgets(temp_check, sizeof(temp_check), check_file)) {
                    strcat(content_check, temp_check);
                }
                fclose(check_file);
                
                // Trim trailing spaces only (preserve newlines)
                int len_check = strlen(content_check);
                while (len_check > 0 && (content_check[len_check-1] == ' ')) {
                    content_check[--len_check] = '\0';
                }
                
                // Quick sentence count
                char (*sent_check)[MAX_BUFFER * 2] = malloc(100 * sizeof(*sent_check));
                if (sent_check) {
                    int num_sent_check = split_sentences(content_check, sent_check, 100);
                    
                    // Bounds validation
                    if (sentence_idx < 0) {
                        send(client_sock_fd, "ERROR: Sentence index cannot be negative\n", 41, 0);
                        free(sent_check);
                        continue;
                    }
                    
                    if (sentence_idx > num_sent_check) {
                        char err[MAX_BUFFER];
                        snprintf(err, sizeof(err), "ERROR: Sentence index %d out of range. File has %d sentences\n", 
                                sentence_idx, num_sent_check);
                        send(client_sock_fd, err, strlen(err), 0);
                        free(sent_check);
                        continue;
                    }
                    
                    if (sentence_idx == num_sent_check && num_sent_check > 0) {
                        if (!is_sentence_complete(sent_check[num_sent_check - 1])) {
                            send(client_sock_fd, "ERROR: Cannot insert new sentence. Last sentence is incomplete\n", 64, 0);
                            free(sent_check);
                            continue;
                        }
                    }
                    
                    free(sent_check);
                }
            }
            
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
            
            // Call interactive write handler
            handle_write_interactive(client_sock_fd, filename_copy, sentence_idx, username_copy);
            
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
                    
                    // Stream character by character, sending words with delay
                    // but preserving newlines
                    char word[MAX_BUFFER] = {0};
                    int word_idx = 0;
                    
                    for (size_t i = 0; i < strlen(content); i++) {
                        char ch = content[i];
                        
                        if (ch == ' ' || ch == '\t') {
                            // End of word - send it if non-empty
                            if (word_idx > 0) {
                                word[word_idx] = '\0';
                                send(client_sock_fd, word, strlen(word), 0);
                                send(client_sock_fd, " ", 1, 0);
                                usleep(100000); // 0.1 second delay
                                word_idx = 0;
                            }
                        } else if (ch == '\n') {
                            // End of word and line - send word if any, then newline
                            if (word_idx > 0) {
                                word[word_idx] = '\0';
                                send(client_sock_fd, word, strlen(word), 0);
                                word_idx = 0;
                            }
                            send(client_sock_fd, "\n", 1, 0);
                            usleep(100000); // 0.1 second delay
                        } else {
                            // Accumulate character into word
                            word[word_idx++] = ch;
                        }
                    }
                    
                    // Send last word if any
                    if (word_idx > 0) {
                        word[word_idx] = '\0';
                        send(client_sock_fd, word, strlen(word), 0);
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
            
            // Check if file has any active locks
            pthread_mutex_lock(&locks_mutex);
            int file_locked = 0;
            for (int i = 0; i < num_locks; i++) {
                if (strcmp(active_locks[i].filename, filename) == 0) {
                    file_locked = 1;
                    break;
                }
            }
            pthread_mutex_unlock(&locks_mutex);
            
            if (file_locked) {
                send(client_sock_fd, "ERROR: Cannot delete file - currently being edited by another user\n", 68, 0);
                char log_buf[MAX_BUFFER];
                snprintf(log_buf, sizeof(log_buf), "DELETE rejected: %s is locked", filename);
                log_message("WARN", log_buf);
                continue;
            }
            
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
            
        } else if (strncmp(buffer, "CREATEFOLDER ", 13) == 0) {
            // CREATEFOLDER <foldername>
            char *folder = buffer + 13;
            if (strlen(folder) == 0) {
                send(client_sock_fd, "ERROR: Folder name empty\n", 26, 0);
                continue;
            }
            // Build full path inside storage_dir
            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", storage_dir, folder);
            // Recursive mkdir for hierarchy
            ensure_dirs(full);
            send(client_sock_fd, "CREATEFOLDER_OK\n", 17, 0);
            char log_cf[MAX_BUFFER]; 
            snprintf(log_cf, sizeof(log_cf), "Created folder hierarchy: %s", full); 
            log_message("INFO", log_cf);
            
        } else if (strncmp(buffer, "MOVE_FILE ", 10) == 0) {
            // MOVE_FILE <oldpath> <newpath>
            char *args = buffer + 10;
            char *oldp = strtok(args, " ");
            char *newp = strtok(NULL, " ");
            if (!oldp || !newp) { 
                send(client_sock_fd, "ERROR: Usage MOVE_FILE <old> <new>\n", 37, 0); 
                continue; 
            }
            char old_full[PATH_MAX]; 
            char new_full[PATH_MAX];
            snprintf(old_full, sizeof(old_full), "%s/%s", storage_dir, oldp);
            snprintf(new_full, sizeof(new_full), "%s/%s", storage_dir, newp);
            // Ensure target folder hierarchy exists
            char temp[PATH_MAX]; 
            strncpy(temp, new_full, sizeof(temp)-1); 
            temp[sizeof(temp)-1]='\0';
            // Get directory part
            char *last_slash = strrchr(temp, '/');
            if (last_slash && last_slash > temp) {
                *last_slash = '\0';
                ensure_dirs(temp);
            }
            if (access(old_full, F_OK) != 0) { 
                send(client_sock_fd, "ERROR: Source file missing\n", 28, 0); 
                continue; 
            }
            if (rename(old_full, new_full) != 0) { 
                send(client_sock_fd, "ERROR: Move failed\n", 20, 0); 
            }
            else { 
                // Also move backup file if it exists
                char old_backup[PATH_MAX];
                char new_backup[PATH_MAX];
                snprintf(old_backup, sizeof(old_backup), "%s.bak", old_full);
                snprintf(new_backup, sizeof(new_backup), "%s.bak", new_full);
                
                if (access(old_backup, F_OK) == 0) {
                    // Backup exists - move it too
                    rename(old_backup, new_backup);
                }
                
                send(client_sock_fd, "MOVE_OK\n", 9, 0); 
                char log_mv[MAX_BUFFER]; 
                snprintf(log_mv, sizeof(log_mv), "Moved file %s -> %s (with backup if exists)", oldp, newp); 
                log_message("INFO", log_mv); 
            }
            
        } else if (strncmp(buffer, "VIEWFOLDER ", 11) == 0) {
            // VIEWFOLDER <foldername>
            char *folder = buffer + 11;
            char full_path[PATH_MAX];
            if (strlen(folder) == 0 || strcmp(folder, "/") == 0) {
                // List root storage directory
                snprintf(full_path, sizeof(full_path), "%s", storage_dir);
            } else {
                snprintf(full_path, sizeof(full_path), "%s/%s", storage_dir, folder);
            }
            
            DIR *dir = opendir(full_path);
            if (!dir) {
                send(client_sock_fd, "ERROR: Folder not found\n", 25, 0);
                continue;
            }
            
            struct dirent *entry;
            int found = 0;
            while ((entry = readdir(dir)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                    continue;
                if (strncmp(entry->d_name, ".", 1) == 0) // Skip hidden files like .checkpoints
                    continue;
                    
                found = 1;
                char item_path[PATH_MAX];
                snprintf(item_path, sizeof(item_path), "%s/%s", full_path, entry->d_name);
                struct stat st;
                char line[MAX_BUFFER];
                if (stat(item_path, &st) == 0) {
                    if (S_ISDIR(st.st_mode)) {
                        snprintf(line, sizeof(line), "[DIR]  %s\n", entry->d_name);
                    } else {
                        snprintf(line, sizeof(line), "[FILE] %s\n", entry->d_name);
                    }
                    send(client_sock_fd, line, strlen(line), 0);
                }
            }
            closedir(dir);
            
            if (!found) {
                send(client_sock_fd, "Folder is empty.\n", 18, 0);
            }
            
        } else if (strncmp(buffer, "CHECKPOINT ", 11) == 0) {
            // CHECKPOINT <filename> <tag>
            char filename[256], tag[256];
            if (sscanf(buffer + 11, "%255s %255s", filename, tag) != 2) {
                send(client_sock_fd, "ERROR: Usage CHECKPOINT <file> <tag>\n", 38, 0); 
                continue; 
            }
            
            char *fn = filename;
            char *tag_ptr = tag;

            char tag_copy[256];
            strncpy(tag_copy, tag_ptr, sizeof(tag_copy)-1); 
            tag_copy[sizeof(tag_copy)-1]='\0';
            sanitize_tag(tag_copy);

            char src_path[PATH_MAX];
            snprintf(src_path, sizeof(src_path), "%s/%s", storage_dir, fn);
            if (access(src_path, F_OK) != 0) { 
                send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                continue; 
            }

            char dest_dir[PATH_MAX];
            snprintf(dest_dir, sizeof(dest_dir), "%s/%s/%s", storage_dir, CHECKPOINTS_DIR, fn);
            ensure_dirs(dest_dir);
            char dest_path[PATH_MAX];
            snprintf(dest_path, sizeof(dest_path), "%s/%s/%s/%s.snap", storage_dir, CHECKPOINTS_DIR, fn, tag_copy);

            pthread_mutex_lock(&file_mutex);
            FILE *src = fopen(src_path, "r");
            if (!src) { 
                pthread_mutex_unlock(&file_mutex); 
                send(client_sock_fd, "ERROR: Cannot open source file\n", 31, 0); 
                continue; 
            }
            FILE *dst = fopen(dest_path, "w");
            if (!dst) { 
                fclose(src); 
                pthread_mutex_unlock(&file_mutex); 
                send(client_sock_fd, "ERROR: Cannot create checkpoint file\n", 38, 0); 
                continue; 
            }
            char buf[4096]; 
            size_t n;
            while ((n=fread(buf,1,sizeof(buf),src))>0) { 
                fwrite(buf,1,n,dst); 
            }
            fclose(src); 
            fclose(dst);
            pthread_mutex_unlock(&file_mutex);

            send(client_sock_fd, "CHECKPOINT_OK\n", 14, 0);
            char lb[MAX_BUFFER]; 
            snprintf(lb, sizeof(lb), "Created checkpoint %s for %s", tag_copy, fn); 
            log_message("INFO", lb);
            
        } else if (strncmp(buffer, "LISTCHECKPOINTS ", 16) == 0) {
            // LISTCHECKPOINTS <filename>
            char filename[256];
            if (sscanf(buffer + 16, "%255s", filename) != 1) {
                send(client_sock_fd, "ERROR: Usage LISTCHECKPOINTS <file>\n", 37, 0); 
                continue; 
            }
            char *fn = filename;
            char dir_path[PATH_MAX];
            char file_path[PATH_MAX];
            snprintf(dir_path, sizeof(dir_path), "%s/%s/%s", storage_dir, CHECKPOINTS_DIR, fn);
            snprintf(file_path, sizeof(file_path), "%s/%s", storage_dir, fn);

            // Get current file modification time
            struct stat file_stat;
            time_t file_mtime = 0;
            if (stat(file_path, &file_stat) == 0) {
                file_mtime = file_stat.st_mtime;
            }

            DIR *dir = opendir(dir_path);
            if (!dir) { 
                send(client_sock_fd, "No checkpoints found.\n", 22, 0); 
                continue; 
            }
            struct dirent *de;
            int any = 0;
            while ((de = readdir(dir)) != NULL) {
                if (strcmp(de->d_name, ".")==0 || strcmp(de->d_name, "..")==0) continue;
                
                // Check checkpoint creation time - only show if created before or at current file time
                char cp_path[PATH_MAX];
                snprintf(cp_path, sizeof(cp_path), "%s/%s", dir_path, de->d_name);
                struct stat cp_stat;
                if (file_mtime > 0 && stat(cp_path, &cp_stat) == 0) {
                    // Only show checkpoints created before/at the current file state
                    if (cp_stat.st_mtime > file_mtime) {
                        continue; // Skip future checkpoints
                    }
                }
                
                if (!any) any = 1;
                // Trim .snap suffix for nicer tag display
                char namebuf[PATH_MAX];
                strncpy(namebuf, de->d_name, sizeof(namebuf)-1); 
                namebuf[sizeof(namebuf)-1]='\0';
                size_t L = strlen(namebuf);
                if (L > 5 && strcmp(namebuf + (L-5), ".snap") == 0) {
                    namebuf[L-5] = '\0';
                }
                char line[MAX_BUFFER];
                snprintf(line, sizeof(line), "---> %s\n", namebuf);
                send(client_sock_fd, line, strlen(line), 0);
            }
            closedir(dir);
            if (!any) send(client_sock_fd, "No checkpoints found.\n", 22, 0);
            
        } else if (strncmp(buffer, "VIEWCHECKPOINT ", 15) == 0) {
            // VIEWCHECKPOINT <filename> <tag>
            char filename[256], tag[256];
            if (sscanf(buffer + 15, "%255s %255s", filename, tag) != 2) {
                send(client_sock_fd, "ERROR: Usage VIEWCHECKPOINT <file> <tag>\n", 42, 0); 
                continue; 
            }
            char *fn = filename;
            char *tag_ptr = tag;
            char tag_copy[256]; 
            strncpy(tag_copy, tag_ptr, sizeof(tag_copy)-1); 
            tag_copy[sizeof(tag_copy)-1]='\0'; 
            sanitize_tag(tag_copy);
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/%s/%s/%s.snap", storage_dir, CHECKPOINTS_DIR, fn, tag_copy);
            FILE *f = fopen(path, "r");
            if (!f) { 
                send(client_sock_fd, "ERROR: Checkpoint not found\n", 29, 0); 
                continue; 
            }
            send(client_sock_fd, "READ_OK\n", 8, 0);
            char buf[4096]; 
            size_t n;
            while ((n=fread(buf,1,sizeof(buf),f))>0) { 
                send(client_sock_fd, buf, n, 0); 
            }
            fclose(f);
            send(client_sock_fd, "\nEND_OF_FILE\n", 13, 0);
            
        } else if (strncmp(buffer, "REVERT ", 7) == 0) {
            // REVERT <filename> <tag>
            char filename[256], tag[256];
            if (sscanf(buffer + 7, "%255s %255s", filename, tag) != 2) {
                send(client_sock_fd, "ERROR: Usage REVERT <file> <tag>\n", 34, 0); 
                continue; 
            }
            char *fn = filename;
            char *tag_ptr = tag;
            char tag_copy[256]; 
            strncpy(tag_copy, tag_ptr, sizeof(tag_copy)-1); 
            tag_copy[sizeof(tag_copy)-1]='\0'; 
            sanitize_tag(tag_copy);

            char src_cp[PATH_MAX];
            snprintf(src_cp, sizeof(src_cp), "%s/%s/%s/%s.snap", storage_dir, CHECKPOINTS_DIR, fn, tag_copy);
            FILE *cp = fopen(src_cp, "r");
            if (!cp) { 
                send(client_sock_fd, "ERROR: Checkpoint not found\n", 29, 0); 
                continue; 
            }

            char dest_path[PATH_MAX], temp_path[PATH_MAX], backup_path[PATH_MAX];
            snprintf(dest_path, sizeof(dest_path), "%s/%s", storage_dir, fn);
            snprintf(temp_path, sizeof(temp_path), "%s/%s.tmp", storage_dir, fn);
            snprintf(backup_path, sizeof(backup_path), "%s/%s.bak", storage_dir, fn);

            pthread_mutex_lock(&file_mutex);
            
            // Save current state as undo backup BEFORE reverting
            if (access(dest_path, F_OK) == 0) {
                // Copy current file to backup for UNDO
                FILE *src_file = fopen(dest_path, "r");
                FILE *bak_file = fopen(backup_path, "w");
                if (src_file && bak_file) {
                    char bak_buf[4096];
                    size_t bak_n;
                    while ((bak_n = fread(bak_buf, 1, sizeof(bak_buf), src_file)) > 0) {
                        fwrite(bak_buf, 1, bak_n, bak_file);
                    }
                    fclose(src_file);
                    fclose(bak_file);
                }
            }
            
            FILE *tmp = fopen(temp_path, "w");
            if (!tmp) { 
                fclose(cp); 
                pthread_mutex_unlock(&file_mutex); 
                send(client_sock_fd, "ERROR: Cannot create temp file\n", 32, 0); 
                continue; 
            }
            char buf[4096]; 
            size_t n; 
            int total_chars=0, total_words=0; 
            char content_accum[MAX_BUFFER*10]={0};
            while ((n=fread(buf,1,sizeof(buf),cp))>0) { 
                fwrite(buf,1,n,tmp); 
                buf[n]='\0'; 
                strncat(content_accum, buf, sizeof(content_accum)-strlen(content_accum)-1); 
            }
            fclose(cp); 
            fclose(tmp);
            if (rename(temp_path, dest_path) != 0) { 
                unlink(temp_path); 
                pthread_mutex_unlock(&file_mutex); 
                send(client_sock_fd, "ERROR: Failed to apply revert\n", 31, 0); 
                continue; 
            }
            pthread_mutex_unlock(&file_mutex);

            // Compute stats
            total_chars = strlen(content_accum);
            char temp_copy[MAX_BUFFER*10]; 
            strncpy(temp_copy, content_accum, sizeof(temp_copy)-1); 
            temp_copy[sizeof(temp_copy)-1]='\0';
            char *tok = strtok(temp_copy, " \t\n");
            while (tok) { 
                total_words++; 
                tok = strtok(NULL, " \t\n"); 
            }

            // Notify Name Server
            int nm_sock = socket(AF_INET, SOCK_STREAM, 0);
            if (nm_sock >= 0) {
                struct sockaddr_in nm_addr; 
                memset(&nm_addr,0,sizeof(nm_addr)); 
                nm_addr.sin_family=AF_INET; 
                nm_addr.sin_port=htons(NM_PORT); 
                inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr);
                if (connect(nm_sock, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) == 0) {
                    char msg[MAX_BUFFER]; 
                    snprintf(msg, sizeof(msg), "UPDATE_STATS %s %d %d %ld\n", fn, total_words, total_chars, time(NULL));
                    send(nm_sock, msg, strlen(msg), 0);
                }
                close(nm_sock);
            }

            send(client_sock_fd, "REVERT_OK\n", 10, 0);
            char lb[MAX_BUFFER]; 
            snprintf(lb, sizeof(lb), "Reverted %s to checkpoint %s", fn, tag_copy); 
            log_message("INFO", lb);
            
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
    // Set connection timeout to avoid long waits
    struct timeval timeout;
    timeout.tv_sec = 5;  // 5 second timeout
    timeout.tv_usec = 0;
    setsockopt(nm_sock_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(nm_sock_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    
    // `connect()` is a "blocking" call that attempts
    // to establish a TCP connection to the server.
    if (connect(nm_sock_fd, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        char err_msg[MAX_BUFFER];
        snprintf(err_msg, sizeof(err_msg), "Could not connect to Name Server at %s:%d - %s", 
                 NM_IP, NM_PORT, strerror(errno));
        log_message("ERROR", err_msg);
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

void print_usage_ss(const char* program) {
    printf("Usage: %s <PORT> [NAME_SERVER_IP] [NAME_SERVER_PORT]\n", program);
    printf("\n");
    printf("Arguments:\n");
    printf("  PORT              Port number for this storage server (required)\n");
    printf("  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)\n");
    printf("  NAME_SERVER_PORT  Port of Name Server (default: 8080)\n");
    printf("\n");
    printf("Environment Variables:\n");
    printf("  NM_IP    Name Server IP address\n");
    printf("  NM_PORT  Name Server port\n");
    printf("\n");
    printf("Examples:\n");
    printf("  %s 9000                           # Port 9000, localhost Name Server\n", program);
    printf("  %s 9000 192.168.1.100             # Remote Name Server at default port\n", program);
    printf("  %s 9000 192.168.1.100 9090        # Remote Name Server with custom port\n", program);
    printf("  NM_IP=192.168.1.100 %s 9000       # Using environment variable\n", program);
}

int main(int argc, char *argv[]) {
    // Fulfills "numbered via cli"
    if (argc < 2 || strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        print_usage_ss(argv[0]);
        exit((argc < 2) ? EXIT_FAILURE : EXIT_SUCCESS);
    }
    
    int ss_port = atoi(argv[1]);
    if (ss_port <= 1024) {
        log_message("ERROR", "Port must be > 1024");
        exit(EXIT_FAILURE);
    }
    
    // Configure Name Server IP and Port from environment
    char* env_ip = getenv("NM_IP");
    char* env_port = getenv("NM_PORT");
    
    if (env_ip) {
        strncpy(NM_IP, env_ip, sizeof(NM_IP) - 1);
    }
    if (env_port) {
        NM_PORT = atoi(env_port);
    }
    
    // Command line arguments override environment variables
    if (argc >= 3) {
        strncpy(NM_IP, argv[2], sizeof(NM_IP) - 1);
        NM_IP[sizeof(NM_IP) - 1] = '\0';
    }
    if (argc >= 4) {
        NM_PORT = atoi(argv[3]);
    }
    
    printf("\n=== Storage Server Configuration ===\n");
    printf("  Port:        %d\n", ss_port);
    printf("  Name Server: %s:%d\n", NM_IP, NM_PORT);
    printf("=====================================\n\n");

    // Set storage directory based on port (each SS has its own directory)
    snprintf(storage_dir, sizeof(storage_dir), "./ss_storage_%d", ss_port);
    self_port = ss_port;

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
        char err_msg[256];
        snprintf(err_msg, sizeof(err_msg), "SS Bind failed on port %d - %s", ss_port, strerror(errno));
        log_message("ERROR", err_msg);
        printf("\nBind Error: %s\n", strerror(errno));
        printf("Possible reasons:\n");
        printf("  1. Port %d is already in use (another process running?)\n", ss_port);
        printf("  2. Permission denied (try port > 1024)\n");
        printf("  3. Run: lsof -i :%d  to see what's using the port\n\n", ss_port);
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
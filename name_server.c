/*
 * - It listens for connections from Clients and Storage Servers.
 * - Clients and Storage Serverscan be on different machines.
 * - It handles user registration ("REGISTER_CLIENT").
 * - It handles new file creation ("CREATE").
 * - It answers requests for the user list ("LIST").
 * - It answers requests for the file list ("VIEW").
 * - It stores user and file metadata persistently in .dat files.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>     // For read, write, close
#include <signal.h>
#include <arpa/inet.h>  // For inet_ntop, htons, etc.
#include <sys/socket.h> // For socket, bind, listen, accept
#include <pthread.h>    // For handling multiple clients

#include "logger.h"     // Our logging function

#define NM_PORT 8080
#define MAX_CONNECTIONS 20
#define MAX_BUFFER 1024
#define MAX_STORAGE_SERVERS 10

// --- Globals for Persistence and State ---

// We need locks (mutexes) to prevent two threads from
// writing to our lists or files at the exact same time.
pthread_mutex_t user_list_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t file_list_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t ss_list_mutex = PTHREAD_MUTEX_INITIALIZER;

// --- Storage Server List (In-Memory Cache) ---
typedef struct {
    char ip[INET_ADDRSTRLEN];
    int port;
    // We could add more data here, like 'is_active' or 'load'
} StorageServer;

StorageServer ss_list[MAX_STORAGE_SERVERS];
int num_storage_servers = 0;

// --- File metadata structure ---
typedef struct {
    char filename[256];
    char owner[100];
    int ss_port1;
    int ss_port2;
    long created_time;
    long modified_time;
    int word_count;
    int char_count;
    int size;
    long last_access_time;
    char last_access_user[100];
    char acl[MAX_BUFFER]; // Format: "user1:RW;user2:R;user3:RW"
} FileMetadata;

// Global variable to control server shutdown
volatile sig_atomic_t server_running = 1;
int server_sock_fd;

// --- Persistence Functions ---

// Gets the next available SS port using round-robin.
// Returns -1 if no storage servers are registered.
int get_available_storage_server() {
    static int next_ss_index = 0; // Static index persists across calls
    int selected_port = -1;

    pthread_mutex_lock(&ss_list_mutex);

    if (num_storage_servers == 0) {
        // No servers available
        log_message("WARN", "CREATE request failed: No Storage Servers registered.");
    } else {
        // Get the SS at the current index
        selected_port = ss_list[next_ss_index].port;
        
        // Move to the next index for the *next* call (round-robin)
        next_ss_index = (next_ss_index + 1) % num_storage_servers;
    }

    pthread_mutex_unlock(&ss_list_mutex);
    return selected_port;
}

// Loads users from 'users.dat' into memory (if needed)
// For now, we just check if a user exists by reading the file.
int check_user_exists(const char* username) {
    FILE* file = fopen("users.dat", "r");
    if (file == NULL) {
        return 0; // File doesn't exist, so user can't exist
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\n")] = 0; // Remove newline
        if (strcmp(line, username) == 0) {
            fclose(file);
            return 1;
        }
    }
    fclose(file);
    return 0;
}

// Appends a new user to the 'users.dat' file
void add_user_to_persistence(const char* username) {
    // "a" means "append" mode
    FILE* file = fopen("users.dat", "a");
    if (file == NULL) {
        log_message("ERROR", "Could not open users.dat for appending");
        return;
    }
    fprintf(file, "%s\n", username);
    fclose(file);
}

// Appends a new file-to-SS mapping to 'files.dat'
// Format: filename,ss_port1,ss_port2,owner,created_time,word_count,char_count,size,last_access_time,last_access_user,acl
void add_file_to_persistence(const char* filename, int ss_port1, int ss_port2, const char* owner) {
    pthread_mutex_lock(&file_list_mutex); // Lock before writing

    FILE* file = fopen("files.dat", "a");
    if (file == NULL) {
        log_message("ERROR", "Could not open files.dat for appending");
        pthread_mutex_unlock(&file_list_mutex);
        return;
    }
    
    long current_time = time(NULL);
    
    // Initialize ACL with owner having RW access
    char acl[MAX_BUFFER];
    snprintf(acl, sizeof(acl), "%s:RW", owner);
    
    // As per project spec, we often need replicas. We'll store two.
    // If only one SS is available, ss_port2 will be -1.
    if (ss_port2 == -1) {
        fprintf(file, "%s,%d,%s,%ld,0,0,0,%ld,%s,%s\n", 
                filename, ss_port1, owner, current_time, current_time, owner, acl);
    } else {
        // We store both assigned ports
        fprintf(file, "%s,%d,%d,%s,%ld,0,0,0,%ld,%s,%s\n", 
                filename, ss_port1, ss_port2, owner, current_time, current_time, owner, acl);
    }
    fclose(file);
    
    pthread_mutex_unlock(&file_list_mutex); // Unlock after writing
}

// ==================== ACL Helper Functions ====================

// Check if user has read access to file (returns 1 if yes, 0 if no)
int has_read_access(const char* filename, const char* username) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        char stored_filename[256], owner[100], acl[MAX_BUFFER];
        int port1, port2;
        long created, word_count, char_count, size, last_access;
        char last_user[100];
        
        // Parse line (handle both formats)
        int matches = sscanf(line, "%255[^,],%d,%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, &port2, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        
        if (matches < 11) {
            matches = sscanf(line, "%255[^,],%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        }
        
        if (strcmp(stored_filename, filename) == 0) {
            fclose(file);
            pthread_mutex_unlock(&file_list_mutex);
            
            // Owner always has access
            if (strcmp(owner, username) == 0) return 1;
            
            // Check ACL
            char acl_copy[MAX_BUFFER];
            strncpy(acl_copy, acl, sizeof(acl_copy) - 1);
            acl_copy[sizeof(acl_copy) - 1] = '\0';
            
            char* token = strtok(acl_copy, ";");
            while (token) {
                char user[100], perms[10];
                if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                    if (strcmp(user, username) == 0) {
                        // Has R or RW access
                        if (strchr(perms, 'R') != NULL) return 1;
                    }
                }
                token = strtok(NULL, ";");
            }
            return 0;
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    return 0;
}

// Check if user has write access to file (returns 1 if yes, 0 if no)
int has_write_access(const char* filename, const char* username) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        char stored_filename[256], owner[100], acl[MAX_BUFFER];
        int port1, port2;
        long created, word_count, char_count, size, last_access;
        char last_user[100];
        
        int matches = sscanf(line, "%255[^,],%d,%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, &port2, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        
        if (matches < 11) {
            matches = sscanf(line, "%255[^,],%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        }
        
        if (strcmp(stored_filename, filename) == 0) {
            fclose(file);
            pthread_mutex_unlock(&file_list_mutex);
            
            // Owner always has write access
            if (strcmp(owner, username) == 0) return 1;
            
            // Check ACL for W permission
            char acl_copy[MAX_BUFFER];
            strncpy(acl_copy, acl, sizeof(acl_copy) - 1);
            acl_copy[sizeof(acl_copy) - 1] = '\0';
            
            char* token = strtok(acl_copy, ";");
            while (token) {
                char user[100], perms[10];
                if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                    if (strcmp(user, username) == 0) {
                        // Must have W access (which implies RW)
                        if (strchr(perms, 'W') != NULL) return 1;
                    }
                }
                token = strtok(NULL, ";");
            }
            return 0;
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    return 0;
}

// Add or update ACL entry for a user on a file
// mode: "R" for read-only, "RW" for read-write
// Returns 1 on success, 0 on failure
int add_acl_entry(const char* filename, const char* username, const char* mode) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char (*lines)[MAX_BUFFER] = malloc(1000 * sizeof(*lines));
    if (!lines) {
        fclose(file);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    int line_count = 0;
    int found = 0;
    
    while (fgets(lines[line_count], MAX_BUFFER, file) && line_count < 1000) {
        char stored_filename[256], owner[100], acl[MAX_BUFFER];
        int port1, port2;
        long created, word_count, char_count, size, last_access;
        char last_user[100];
        
        int matches = sscanf(lines[line_count], "%255[^,],%d,%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, &port2, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        
        if (matches < 11) {
            matches = sscanf(lines[line_count], "%255[^,],%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
            port2 = -1;
        }
        
        if (strcmp(stored_filename, filename) == 0) {
            found = 1;
            
            // Build new ACL
            char new_acl[MAX_BUFFER] = "";
            int user_found = 0;
            
            // Parse existing ACL
            char acl_copy[MAX_BUFFER];
            strncpy(acl_copy, acl, sizeof(acl_copy) - 1);
            acl_copy[sizeof(acl_copy) - 1] = '\0';
            
            char* token = strtok(acl_copy, ";");
            while (token) {
                char user[100], perms[10];
                if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                    if (strcmp(user, username) == 0) {
                        // Update existing entry
                        user_found = 1;
                        if (strlen(new_acl) > 0) strcat(new_acl, ";");
                        strcat(new_acl, username);
                        strcat(new_acl, ":");
                        strcat(new_acl, mode);
                    } else {
                        // Keep existing entry
                        if (strlen(new_acl) > 0) strcat(new_acl, ";");
                        strcat(new_acl, user);
                        strcat(new_acl, ":");
                        strcat(new_acl, perms);
                    }
                }
                token = strtok(NULL, ";");
            }
            
            // If user not found, add new entry
            if (!user_found) {
                if (strlen(new_acl) > 0) strcat(new_acl, ";");
                strcat(new_acl, username);
                strcat(new_acl, ":");
                strcat(new_acl, mode);
            }
            
            // Reconstruct line
            if (port2 == -1) {
                snprintf(lines[line_count], MAX_BUFFER, "%s,%d,%s,%ld,%ld,%ld,%ld,%ld,%s,%s\n",
                        stored_filename, port1, owner, created, word_count, char_count, 
                        size, last_access, last_user, new_acl);
            } else {
                snprintf(lines[line_count], MAX_BUFFER, "%s,%d,%d,%s,%ld,%ld,%ld,%ld,%ld,%s,%s\n",
                        stored_filename, port1, port2, owner, created, word_count, char_count, 
                        size, last_access, last_user, new_acl);
            }
        }
        line_count++;
    }
    fclose(file);
    
    if (!found) {
        free(lines);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    // Write back
    file = fopen("files.dat", "w");
    if (!file) {
        free(lines);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    for (int i = 0; i < line_count; i++) {
        fputs(lines[i], file);
    }
    fclose(file);
    free(lines);
    pthread_mutex_unlock(&file_list_mutex);
    return 1;
}

// Remove ACL entry for a user on a file
// Returns 1 on success, 0 on failure
int remove_acl_entry(const char* filename, const char* username, const char* owner) {
    // Cannot remove owner's access
    if (strcmp(username, owner) == 0) {
        return 0;
    }
    
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char (*lines)[MAX_BUFFER] = malloc(1000 * sizeof(*lines));
    if (!lines) {
        fclose(file);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    int line_count = 0;
    int found = 0;
    
    while (fgets(lines[line_count], MAX_BUFFER, file) && line_count < 1000) {
        char stored_filename[256], file_owner[100], acl[MAX_BUFFER];
        int port1, port2;
        long created, word_count, char_count, size, last_access;
        char last_user[100];
        
        int matches = sscanf(lines[line_count], "%255[^,],%d,%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, &port2, file_owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
        
        if (matches < 11) {
            matches = sscanf(lines[line_count], "%255[^,],%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, file_owner, &created, 
                           &word_count, &char_count, &size, &last_access, last_user, acl);
            port2 = -1;
        }
        
        if (strcmp(stored_filename, filename) == 0) {
            found = 1;
            
            // Build new ACL without the specified user
            char new_acl[MAX_BUFFER] = "";
            
            char acl_copy[MAX_BUFFER];
            strncpy(acl_copy, acl, sizeof(acl_copy) - 1);
            acl_copy[sizeof(acl_copy) - 1] = '\0';
            
            char* token = strtok(acl_copy, ";");
            while (token) {
                char user[100], perms[10];
                if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                    if (strcmp(user, username) != 0) {
                        // Keep this entry
                        if (strlen(new_acl) > 0) strcat(new_acl, ";");
                        strcat(new_acl, user);
                        strcat(new_acl, ":");
                        strcat(new_acl, perms);
                    }
                }
                token = strtok(NULL, ";");
            }
            
            // Reconstruct line
            if (port2 == -1) {
                snprintf(lines[line_count], MAX_BUFFER, "%s,%d,%s,%ld,%ld,%ld,%ld,%ld,%s,%s\n",
                        stored_filename, port1, file_owner, created, word_count, char_count, 
                        size, last_access, last_user, new_acl);
            } else {
                snprintf(lines[line_count], MAX_BUFFER, "%s,%d,%d,%s,%ld,%ld,%ld,%ld,%ld,%s,%s\n",
                        stored_filename, port1, port2, file_owner, created, word_count, char_count, 
                        size, last_access, last_user, new_acl);
            }
        }
        line_count++;
    }
    fclose(file);
    
    if (!found) {
        free(lines);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    // Write back
    file = fopen("files.dat", "w");
    if (!file) {
        free(lines);
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    for (int i = 0; i < line_count; i++) {
        fputs(lines[i], file);
    }
    fclose(file);
    free(lines);
    pthread_mutex_unlock(&file_list_mutex);
    return 1;
}

// Get file metadata (returns 1 if found, 0 if not)
int get_file_metadata(const char* filename, FileMetadata* meta) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        char stored_filename[256];
        int port1, port2;
        
        int matches = sscanf(line, "%255[^,],%d,%d,%99[^,],%ld,%d,%d,%d,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, &port2, meta->owner, &meta->created_time, 
                           &meta->word_count, &meta->char_count, &meta->size, 
                           &meta->last_access_time, meta->last_access_user, meta->acl);
        
        if (matches < 11) {
            matches = sscanf(line, "%255[^,],%d,%99[^,],%ld,%d,%d,%d,%ld,%99[^,],%[^\n]",
                           stored_filename, &port1, meta->owner, &meta->created_time, 
                           &meta->word_count, &meta->char_count, &meta->size,
                           &meta->last_access_time, meta->last_access_user, meta->acl);
            meta->ss_port2 = -1;
        } else {
            meta->ss_port2 = port2;
        }
        
        if (strcmp(stored_filename, filename) == 0) {
            strncpy(meta->filename, filename, sizeof(meta->filename) - 1);
            meta->filename[sizeof(meta->filename) - 1] = '\0';
            meta->ss_port1 = port1;
            fclose(file);
            pthread_mutex_unlock(&file_list_mutex);
            return 1;
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    return 0;
}

// Get owner of a file
int get_file_owner(const char* filename, char* owner) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        char stored_filename[256], stored_owner[100];
        
        // Just extract filename and owner
        if (sscanf(line, "%255[^,],%*d,%*d,%99[^,]", stored_filename, stored_owner) >= 2 ||
            sscanf(line, "%255[^,],%*d,%99[^,]", stored_filename, stored_owner) >= 2) {
            if (strcmp(stored_filename, filename) == 0) {
                strncpy(owner, stored_owner, 99);
                owner[99] = '\0';
                fclose(file);
                pthread_mutex_unlock(&file_list_mutex);
                return 1;
            }
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    return 0;
}

// Update file statistics in files.dat
void update_file_stats(const char* filename, int word_count, int char_count, long modified_time) {
    char log_buf[MAX_BUFFER];
    
    // LOG IMMEDIATELY - before ANY other operation
    snprintf(log_buf, sizeof(log_buf), "update_file_stats ENTRY: fn=%s, wc=%d, cc=%d, mt=%ld", 
             filename, word_count, char_count, modified_time);
    log_message("DEBUG", log_buf);
    
    pthread_mutex_lock(&file_list_mutex);
    
    snprintf(log_buf, sizeof(log_buf), "update_file_stats after mutex lock");
    log_message("DEBUG", log_buf);
    
    FILE* file = fopen("files.dat", "r");
    if (file == NULL) {
        log_message("ERROR", "update_file_stats: Cannot open files.dat");
        pthread_mutex_unlock(&file_list_mutex);
        return;
    }
    
    // Use dynamic allocation to avoid stack overflow
    char (*lines)[MAX_BUFFER] = malloc(1000 * sizeof(*lines));
    if (lines == NULL) {
        log_message("ERROR", "Failed to allocate memory for lines");
        fclose(file);
        pthread_mutex_unlock(&file_list_mutex);
        return;
    }
    
    int num_lines = 0;
    int found_idx = -1;
    
    // Read all lines
    while (fgets(lines[num_lines], MAX_BUFFER, file) && num_lines < 1000) {
        lines[num_lines][strcspn(lines[num_lines], "\n")] = 0;
        
        // Check if this is the file we want to update
        char temp[MAX_BUFFER];
        strncpy(temp, lines[num_lines], sizeof(temp) - 1);
        temp[sizeof(temp) - 1] = '\0';
        
        char* fname = strtok(temp, ",");
        if (fname && strcmp(fname, filename) == 0) {
            found_idx = num_lines;
            snprintf(log_buf, sizeof(log_buf), "Found file at line %d: %s", found_idx, lines[found_idx]);
            log_message("DEBUG", log_buf);
        }
        num_lines++;
    }
    fclose(file);
    
    snprintf(log_buf, sizeof(log_buf), "Read %d lines, found_idx=%d", num_lines, found_idx);
    log_message("DEBUG", log_buf);
    snprintf(log_buf, sizeof(log_buf), "Read %d lines, found_idx=%d", num_lines, found_idx);
    log_message("DEBUG", log_buf);
    
    // Update the line if found
    if (found_idx >= 0) {
        log_message("DEBUG", "Starting to parse line");
        
        // Parse the existing line - need to preserve all fields
        char temp[MAX_BUFFER];
        strncpy(temp, lines[found_idx], sizeof(temp) - 1);
        temp[sizeof(temp) - 1] = '\0';
        
        snprintf(log_buf, sizeof(log_buf), "Parsing: %s", temp);
        log_message("DEBUG", log_buf);
        
        // Count commas to determine format
        int comma_count = 0;
        for (int i = 0; temp[i]; i++) {
            if (temp[i] == ',') comma_count++;
        }
        
        snprintf(log_buf, sizeof(log_buf), "Comma count: %d", comma_count);
        log_message("DEBUG", log_buf);
        
        // Parse based on comma count
        // Current format: filename,port,owner,created,words,chars,size,last_access,last_user,acl (9 commas)
        // Legacy format: filename,port1,port2,owner,timestamp,words,chars (6 commas)
        
        char filename_buf[256] = "";
        char port_buf[20] = "";
        char owner_buf[100] = "";
        char acl_buf[MAX_BUFFER] = "";
        long created_time = modified_time;
        long last_access = modified_time;
        char last_user[100] = "";
        int old_words = 0;
        int old_chars = 0;
        int old_size = 0;
        
        int parsed_ok = 0;
        
        if (comma_count == 9) {
            // Current format: filename,port,owner,created,words,chars,size,last_access,last_user,acl
            int n = sscanf(temp, "%255[^,],%19[^,],%99[^,],%ld,%d,%d,%d,%ld,%99[^,],%[^\n]",
                   filename_buf, port_buf, owner_buf, &created_time, 
                   &old_words, &old_chars, &old_size, &last_access, last_user, acl_buf);
            parsed_ok = (n >= 10);
            snprintf(log_buf, sizeof(log_buf), "Parsed current format: n=%d, fn=%s, port=%s", 
                     n, filename_buf, port_buf);
            log_message("DEBUG", log_buf);
        } else {
            // Unknown or legacy format - log error
            snprintf(log_buf, sizeof(log_buf), "Unknown format with %d commas", comma_count);
            log_message("ERROR", log_buf);
            free(lines);
            pthread_mutex_unlock(&file_list_mutex);
            return;
        }
        
        if (!parsed_ok) {
            log_message("ERROR", "Failed to parse line");
            free(lines);
            pthread_mutex_unlock(&file_list_mutex);
            return;
        }
        
        log_message("DEBUG", "About to reconstruct line");
        
        // Reconstruct line with updated stats (keep all fields)
        // Format: filename,port,owner,created,words,chars,size,last_access,last_user,acl
        int bytes_written = word_count + char_count; // Approximate size
        int snprintf_result = snprintf(lines[found_idx], MAX_BUFFER, 
                "%s,%s,%s,%ld,%d,%d,%d,%ld,%s,%s",
                filename_buf, port_buf, owner_buf, created_time,
                word_count, char_count, bytes_written,
                modified_time, owner_buf, acl_buf);  // Use owner as last_user
        
        snprintf(log_buf, sizeof(log_buf), "snprintf result: %d, new line: %s", snprintf_result, lines[found_idx]);
        log_message("DEBUG", log_buf);
    }
    
    log_message("DEBUG", "About to write back to file");
    
    // Write back
    file = fopen("files.dat", "w");
    if (file) {
        for (int i = 0; i < num_lines; i++) {
            fprintf(file, "%s\n", lines[i]);
        }
        fclose(file);
        log_message("INFO", "Successfully updated files.dat");
    } else {
        log_message("ERROR", "Failed to open files.dat for writing");
    }
    
    free(lines);
    pthread_mutex_unlock(&file_list_mutex);
    log_message("DEBUG", "update_file_stats completed");
}

// Check if file already exists
int check_file_exists(const char* filename) {
    FILE* file = fopen("files.dat", "r");
    if (file == NULL) {
        return 0; // File doesn't exist, so filename can't exist
    }
    
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) == 0) continue;
        
        char temp_line[MAX_BUFFER];
        strcpy(temp_line, line);
        
        char* fname = strtok(temp_line, ",");
        if (fname && strcmp(fname, filename) == 0) {
            fclose(file);
            return 1; // File exists
        }
    }
    fclose(file);
    return 0; // File doesn't exist
}

// Find which SS stores a given file
int find_file_storage_server(const char* filename, char* ss_ip, int* ss_port) {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (file == NULL) {
        pthread_mutex_unlock(&file_list_mutex);
        return 0;
    }
    
    char line[MAX_BUFFER];
    int found = 0;
    
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) == 0) continue;
        
        char temp_line[MAX_BUFFER];
        strcpy(temp_line, line);
        
        char* fname = strtok(temp_line, ",");
        char* port1_str = strtok(NULL, ",");
        
        if (fname && strcmp(fname, filename) == 0 && port1_str) {
            *ss_port = atoi(port1_str);
            
            // Find IP for this port
            pthread_mutex_lock(&ss_list_mutex);
            for (int i = 0; i < num_storage_servers; i++) {
                if (ss_list[i].port == *ss_port) {
                    strcpy(ss_ip, ss_list[i].ip);
                    found = 1;
                    break;
                }
            }
            pthread_mutex_unlock(&ss_list_mutex);
            break;
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    return found;
}

// --- Client/SS Handling ---

// Helper function to find IP for a given port.
// NOTE: This function *must* be called while ss_list_mutex is locked!
const char* get_ip_for_port(int port) {
    for (int i = 0; i < num_storage_servers; i++) {
        if (ss_list[i].port == port) {
            return ss_list[i].ip;
        }
    }
    return "UNKNOWN_IP"; // Fallback in case SS disconnected
}

// This function runs in a new thread for *each* connection.
void* handle_connection(void* arg) {
    int client_sock_fd = *(int*)arg;
    free(arg);
    char buffer[MAX_BUFFER];
    char log_buf[MAX_BUFFER + 200];
    
    // This thread will now live on to serve this specific client
    // until they disconnect.
    char registered_username[MAX_BUFFER] = {0};
    int is_authenticated = 0;

    // --- Main Command Loop for this Client ---
    // Keep reading commands from this one client
    ssize_t bytes_read;
    while ((bytes_read = read(client_sock_fd, buffer, sizeof(buffer) - 1)) > 0) {
        buffer[bytes_read] = '\0'; // Null-terminate the string
        buffer[strcspn(buffer, "\n")] = 0; // Remove newline

        sprintf(log_buf, "Received from socket %d: %s", client_sock_fd, buffer);
        log_message("DEBUG", log_buf);

        if (!is_authenticated) {
            // --- 1. Handle Initial Registration ---
            // The *first* command *must* be REGISTER_CLIENT or REGISTER_SS
            if (strncmp(buffer, "REGISTER_CLIENT ", 16) == 0) {
                char* username = buffer + 16;
                
                // --- CRITICAL SECTION: Lock mutex ---
                pthread_mutex_lock(&user_list_mutex);
                if (!check_user_exists(username)) {
                    add_user_to_persistence(username);
                    sprintf(log_buf, "New user '%s' created.", username);
                    log_message("INFO", log_buf);
                } else {
                    sprintf(log_buf, "User '%s' logged in.", username);
                    log_message("INFO", log_buf);
                }
                // --- END CRITICAL SECTION: Unlock ---
                pthread_mutex_unlock(&user_list_mutex);

                // This thread is now "logged in" as this user
                strcpy(registered_username, username);
                is_authenticated = 1;
                
                // Send "OK" acknowledgment back to client
                send(client_sock_fd, "REG_OK\n", 7, 0);

            } else if (strncmp(buffer, "REGISTER_SS ", 12) == 0) {
                char* port_str = buffer + 12;
                int ss_port = atoi(port_str);
                
                // Get the IP address of the connecting Storage Server
                struct sockaddr_in peer_addr;
                socklen_t peer_addr_len = sizeof(peer_addr);
                getpeername(client_sock_fd, (struct sockaddr*)&peer_addr, &peer_addr_len);
                char peer_ip[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &peer_addr.sin_addr, peer_ip, INET_ADDRSTRLEN);

                // --- CRITICAL SECTION: Add to SS list ---
                pthread_mutex_lock(&ss_list_mutex);
                if (num_storage_servers < MAX_STORAGE_SERVERS) {
                    if (ss_port > 0) {
                        strcpy(ss_list[num_storage_servers].ip, peer_ip);
                        ss_list[num_storage_servers].port = ss_port;
                        num_storage_servers++;
                        
                        sprintf(log_buf, "Storage Server registered from %s:%d (Total SS: %d)", 
                                peer_ip, ss_port, num_storage_servers);
                        log_message("INFO", log_buf);
                        send(client_sock_fd, "SS_REG_OK\n", 10, 0);
                    } else {
                        log_message("WARN", "Invalid port 0 from SS registration");
                        send(client_sock_fd, "ERROR: Invalid port.\n", 20, 0);
                    }
                } else {
                    log_message("WARN", "Max Storage Servers reached. Registration denied.");
                    send(client_sock_fd, "ERROR: Name Server is full.\n", 28, 0);
                }
                pthread_mutex_unlock(&ss_list_mutex);
                // --- END CRITICAL SECTION ---
                
                // This thread can now exit, its job (registration) is done.
                break;  
            } else if (strncmp(buffer, "UPDATE_STATS ", 13) == 0) {
                // Format: UPDATE_STATS <filename> <word_count> <char_count> <timestamp>
                log_message("DEBUG", "Received UPDATE_STATS command");
                
                char filename_copy[256] = "";
                int word_count = 0;
                int char_count = 0;
                long modified_time = time(NULL);
                
                // Use sscanf instead of strtok to avoid pointer issues
                char temp_buf[MAX_BUFFER];
                strncpy(temp_buf, buffer + 13, sizeof(temp_buf) - 1);
                temp_buf[sizeof(temp_buf) - 1] = '\0';
                
                char log_msg[MAX_BUFFER];
                snprintf(log_msg, sizeof(log_msg), "Parsing: %s", temp_buf);
                log_message("DEBUG", log_msg);
                
                int n = sscanf(temp_buf, "%255s %d %d %ld", 
                       filename_copy, &word_count, &char_count, &modified_time);
                
                snprintf(log_msg, sizeof(log_msg), "sscanf returned %d values", n);
                log_message("DEBUG", log_msg);
                
                if (n >= 4 && strlen(filename_copy) > 0) {
                    snprintf(log_msg, sizeof(log_msg), "About to call update_file_stats");
                    log_message("DEBUG", log_msg);
                    
                    snprintf(log_msg, sizeof(log_msg), "Parameters: fn='%s' len=%zu, wc=%d, cc=%d, mt=%ld", 
                            filename_copy, strlen(filename_copy), word_count, char_count, modified_time);
                    log_message("DEBUG", log_msg);
                    
                    // Call the function
                    update_file_stats(filename_copy, word_count, char_count, modified_time);
                    
                    log_message("DEBUG", "Returned from update_file_stats");
                    
                    snprintf(log_msg, sizeof(log_msg), 
                            "Updated stats for %s: %d words, %d chars", 
                            filename_copy, word_count, char_count);
                    log_message("INFO", log_msg);
                } else {
                    snprintf(log_msg, sizeof(log_msg), "Parse failed: n=%d, strlen=%zu", n, strlen(filename_copy));
                    log_message("ERROR", log_msg);
                }
                
                // This thread can exit after updating stats
                break;
            } else {
                log_message("WARN", "First command was not REGISTER. Closing connection.");
                send(client_sock_fd, "ERROR: Must register first.\n", 28, 0);
                break;
            }
        } else {
            // --- 2. Handle Authenticated Commands ---
            
            if (strcmp(buffer, "LIST") == 0) {
                // Format: ---> username\n for each user
                pthread_mutex_lock(&user_list_mutex);
                FILE* file = fopen("users.dat", "r");
                if (file == NULL) {
                    log_message("INFO", "LIST request, but no users.dat file.");
                    send(client_sock_fd, "No users in system.\n", 20, 0);
                } else {
                    char response[MAX_BUFFER * 2] = {0};
                    char line[MAX_BUFFER];
                    int has_users = 0;
                    
                    while (fgets(line, sizeof(line), file)) {
                        line[strcspn(line, "\n")] = 0;
                        if (strlen(line) > 0) {
                            strcat(response, "---> ");
                            strcat(response, line);
                            strcat(response, "\n");
                            has_users = 1;
                        }
                    }
                    fclose(file);
                    
                    if (!has_users) {
                        send(client_sock_fd, "No users in system.\n", 20, 0);
                    } else {
                        send(client_sock_fd, response, strlen(response), 0);
                    }
                }
                pthread_mutex_unlock(&user_list_mutex);

            } else if (strncmp(buffer, "VIEW", 4) == 0) {
                // Parse flags: VIEW, VIEW -a, VIEW -l, VIEW -al
                char* flags = buffer + 4;
                while (*flags == ' ') flags++; // Skip spaces
                
                int show_all = 0;
                int show_details = 0;
                
                if (strstr(flags, "-a") != NULL || strstr(flags, "-al") != NULL || strstr(flags, "-la") != NULL) {
                    show_all = 1;
                }
                if (strstr(flags, "-l") != NULL || strstr(flags, "-al") != NULL || strstr(flags, "-la") != NULL) {
                    show_details = 1;
                }
                
                char response[MAX_BUFFER * 10] = {0};
                char line[MAX_BUFFER];
                
                pthread_mutex_lock(&file_list_mutex);
                pthread_mutex_lock(&ss_list_mutex);

                FILE* file = fopen("files.dat", "r");
                if (file == NULL) {
                    log_message("INFO", "VIEW request, but no files.dat file.");
                    strcpy(response, "No files in system.\n");
                } else {
                    int has_files = 0;
                    
                    // If showing details, print header
                    if (show_details) {
                        strcat(response, "|--------------|---------|---------|--------------------|---------------|\n");
                        strcat(response, "|   Filename   |  Words  |  Chars  |  Last Modified     |     Owner     |\n");
                        strcat(response, "|--------------|---------|---------|--------------------|---------------|\n");
                    }
                    
                    while (fgets(line, sizeof(line), file)) {
                        line[strcspn(line, "\n")] = 0;
                        if (strlen(line) == 0) continue;

                        char temp_line[MAX_BUFFER];
                        strcpy(temp_line, line);

                        // Parse: filename,port1[,port2],owner,created,word_count,char_count,size,last_access,last_user,acl
                        char filename[256], owner[100], acl[MAX_BUFFER];
                        int port1, port2;
                        long created, word_count, char_count, size, last_access;
                        char last_user[100];
                        
                        int matches = sscanf(line, "%255[^,],%d,%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                                           filename, &port1, &port2, owner, &created, 
                                           &word_count, &char_count, &size, &last_access, last_user, acl);
                        
                        if (matches < 11) {
                            // Try old format or format without port2
                            matches = sscanf(line, "%255[^,],%d,%99[^,],%ld,%ld,%ld,%ld,%ld,%99[^,],%[^\n]",
                                           filename, &port1, owner, &created, 
                                           &word_count, &char_count, &size, &last_access, last_user, acl);
                            if (matches < 10) {
                                // Very old format: filename,port,owner,timestamp,words,chars
                                matches = sscanf(line, "%255[^,],%d,%99[^,],%ld,%ld,%ld",
                                               filename, &port1, owner, &created, 
                                               &word_count, &char_count);
                                if (matches < 6) continue;
                                strcpy(acl, owner);
                                strcat(acl, ":RW");
                                size = 0;
                                last_access = created;
                                strcpy(last_user, owner);
                            }
                        }
                        
                        // Access control check (unless -a flag is set)
                        if (!show_all) {
                            // Check if current user has access
                            int has_access = 0;
                            
                            // Owner always has access
                            if (strcmp(owner, registered_username) == 0) {
                                has_access = 1;
                            } else {
                                // Check ACL
                                char acl_copy[MAX_BUFFER];
                                strncpy(acl_copy, acl, sizeof(acl_copy) - 1);
                                acl_copy[sizeof(acl_copy) - 1] = '\0';
                                
                                char* token = strtok(acl_copy, ";");
                                while (token) {
                                    char user[100], perms[10];
                                    if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                                        if (strcmp(user, registered_username) == 0) {
                                            has_access = 1;
                                            break;
                                        }
                                    }
                                    token = strtok(NULL, ";");
                                }
                            }
                            
                            if (!has_access) continue; // Skip this file
                        }
                        
                        has_files = 1;
                        
                        if (show_details) {
                            // Format time
                            char time_str[20];
                            struct tm* tm_info = localtime(&last_access);
                            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", tm_info);
                            
                            char detail_line[MAX_BUFFER];
                            snprintf(detail_line, sizeof(detail_line), 
                                    "| %-12s | %7ld | %7ld | %-18s | %-13s |\n",
                                    filename, word_count, char_count, time_str, owner);
                            strcat(response, detail_line);
                        } else {
                            // Simple format: ---> filename
                            strcat(response, "---> ");
                            strcat(response, filename);
                            strcat(response, "\n");
                        }
                    }
                    fclose(file);
                    
                    if (show_details && has_files) {
                        strcat(response, "|--------------|---------|---------|--------------------|---------------|\n");
                    }
                    
                    if (!has_files) {
                        strcpy(response, "No files in system.\n");
                    }
                }

                pthread_mutex_unlock(&ss_list_mutex);
                pthread_mutex_unlock(&file_list_mutex);

                send(client_sock_fd, response, strlen(response), 0);
            
            } else if (strncmp(buffer, "CREATE ", 7) == 0) {
                char* filename = buffer + 7;
                if (strlen(filename) == 0) {
                    send(client_sock_fd, "ERROR: Filename cannot be empty.\n", 32, 0);
                } else {
                    // Check if file already exists
                    pthread_mutex_lock(&file_list_mutex);
                    int file_exists = check_file_exists(filename);
                    pthread_mutex_unlock(&file_list_mutex);
                    
                    if (file_exists) {
                        char error_msg[MAX_BUFFER];
                        snprintf(error_msg, sizeof(error_msg), 
                                "ERROR: File '%s' already exists.\n", filename);
                        send(client_sock_fd, error_msg, strlen(error_msg), 0);
                        
                        sprintf(log_buf, "User '%s' tried to create duplicate file '%s'", 
                                registered_username, filename);
                        log_message("WARN", log_buf);
                    } else {
                        // Get SS for this file using round-robin (single server only)
                        int ss_port1 = get_available_storage_server();
                    
                        // Check if we have at least one SS
                        if (ss_port1 == -1) {
                            send(client_sock_fd, "ERROR: No Storage Servers available.\n", 36, 0);
                        } else {
                            pthread_mutex_lock(&ss_list_mutex);
                            const char* ss_ip1 = NULL;
                            
                            // Find IP for the SS
                            for (int i = 0; i < num_storage_servers; i++) {
                                if (ss_list[i].port == ss_port1) {
                                    ss_ip1 = ss_list[i].ip;
                                    break;
                                }
                            }
                            pthread_mutex_unlock(&ss_list_mutex);
                            
                            // Store file metadata (no replication, so ss_port2 = -1)
                            add_file_to_persistence(filename, ss_port1, -1, registered_username);
                        
                            // Forward CREATE to Storage Server
                            if (ss_ip1) {
                                int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
                                if (ss_sock >= 0) {
                                    struct sockaddr_in ss_addr;
                                    memset(&ss_addr, 0, sizeof(ss_addr));
                                    ss_addr.sin_family = AF_INET;
                                    ss_addr.sin_port = htons(ss_port1);
                                    inet_pton(AF_INET, ss_ip1, &ss_addr.sin_addr);
                                    
                                    if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) == 0) {
                                        char create_cmd[MAX_BUFFER];
                                        snprintf(create_cmd, sizeof(create_cmd), "CREATE %s %s\n", 
                                                filename, registered_username);
                                        send(ss_sock, create_cmd, strlen(create_cmd), 0);
                                        
                                        char ack[100];
                                        read(ss_sock, ack, sizeof(ack));
                                    }
                                    close(ss_sock);
                                }
                                
                                sprintf(log_buf, "User '%s' created file '%s' (assigned to SS %d)", 
                                    registered_username, filename, ss_port1);
                                log_message("INFO", log_buf);
                                
                                char response[100];
                                sprintf(response, "File '%s' created successfully.\n", filename);
                                send(client_sock_fd, response, strlen(response), 0);
                            }
                        }
                    }
                }
            } else if (strncmp(buffer, "READ ", 5) == 0) {
                char* filename = buffer + 5;
                char ss_ip[INET_ADDRSTRLEN];
                int ss_port;
                
                // Check read access
                if (!has_read_access(filename, registered_username)) {
                    send(client_sock_fd, "ERROR: You don't have read access to this file.\n", 48, 0);
                    sprintf(log_buf, "User '%s' denied READ access to '%s'", 
                            registered_username, filename);
                    log_message("WARN", log_buf);
                } else if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                    char response[MAX_BUFFER];
                    snprintf(response, sizeof(response), "READ_INFO %s %d\n", ss_ip, ss_port);
                    send(client_sock_fd, response, strlen(response), 0);
                    
                    sprintf(log_buf, "User '%s' requested READ for '%s' -> SS %s:%d", 
                            registered_username, filename, ss_ip, ss_port);
                    log_message("INFO", log_buf);
                } else {
                    send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
                }
                
            } else if (strncmp(buffer, "WRITE ", 6) == 0) {
                // Format: WRITE <filename> <sentence_idx>
                char* token = strtok(buffer + 6, " ");
                char* filename = token;
                token = strtok(NULL, " ");
                int sentence_idx = token ? atoi(token) : 0;
                
                char ss_ip[INET_ADDRSTRLEN];
                int ss_port;
                
                // Check write access
                if (!has_write_access(filename, registered_username)) {
                    send(client_sock_fd, "ERROR: You don't have write access to this file.\n", 49, 0);
                    sprintf(log_buf, "User '%s' denied WRITE access to '%s'", 
                            registered_username, filename);
                    log_message("WARN", log_buf);
                } else if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                    char response[MAX_BUFFER];
                    snprintf(response, sizeof(response), "WRITE_INFO %s %d %d\n", ss_ip, ss_port, sentence_idx);
                    send(client_sock_fd, response, strlen(response), 0);
                    
                    sprintf(log_buf, "User '%s' requested WRITE for '%s' -> SS %s:%d (sentence %d)", 
                            registered_username, filename, ss_ip, ss_port, sentence_idx);
                    log_message("INFO", log_buf);
                } else {
                    send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
                }
                
            } else if (strncmp(buffer, "ADDACCESS ", 10) == 0) {
                // Format: ADDACCESS [-R|-W] <filename> <username>
                char flag[10] = "-R"; // default
                char filename[256], target_user[100];
                
                char* args = buffer + 10;
                if (sscanf(args, "%9s %255s %99s", flag, filename, target_user) < 3) {
                    // Try without flag (default to -R)
                    if (sscanf(args, "%255s %99s", filename, target_user) == 2) {
                        strcpy(flag, "-R");
                    } else {
                        send(client_sock_fd, "ERROR: Invalid ADDACCESS syntax. Usage: ADDACCESS [-R|-W] <filename> <username>\n", 81, 0);
                        continue;
                    }
                }
                
                // Verify that current user is the owner
                char owner[100];
                if (!get_file_owner(filename, owner)) {
                    send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
                } else if (strcmp(owner, registered_username) != 0) {
                    send(client_sock_fd, "ERROR: Only the file owner can grant access.\n", 46, 0);
                    sprintf(log_buf, "User '%s' tried to grant access to '%s' (not owner)", 
                            registered_username, filename);
                    log_message("WARN", log_buf);
                } else if (!check_user_exists(target_user)) {
                    send(client_sock_fd, "ERROR: Target user does not exist.\n", 35, 0);
                } else {
                    // Determine mode
                    const char* mode = "R";
                    if (strcmp(flag, "-W") == 0) {
                        mode = "RW";
                    }
                    
                    if (add_acl_entry(filename, target_user, mode)) {
                        char response[MAX_BUFFER];
                        snprintf(response, sizeof(response), 
                                "Access granted: '%s' now has %s access to '%s'.\n", 
                                target_user, mode, filename);
                        send(client_sock_fd, response, strlen(response), 0);
                        
                        sprintf(log_buf, "User '%s' granted %s access to '%s' for '%s'", 
                                registered_username, mode, filename, target_user);
                        log_message("INFO", log_buf);
                    } else {
                        send(client_sock_fd, "ERROR: Failed to grant access.\n", 31, 0);
                    }
                }
                
            } else if (strncmp(buffer, "REMACCESS ", 10) == 0) {
                // Format: REMACCESS <filename> <username>
                char filename[256], target_user[100];
                
                if (sscanf(buffer + 10, "%255s %99s", filename, target_user) != 2) {
                    send(client_sock_fd, "ERROR: Invalid REMACCESS syntax. Usage: REMACCESS <filename> <username>\n", 73, 0);
                } else {
                    // Verify that current user is the owner
                    char owner[100];
                    if (!get_file_owner(filename, owner)) {
                        send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
                    } else if (strcmp(owner, registered_username) != 0) {
                        send(client_sock_fd, "ERROR: Only the file owner can remove access.\n", 47, 0);
                        sprintf(log_buf, "User '%s' tried to remove access from '%s' (not owner)", 
                                registered_username, filename);
                        log_message("WARN", log_buf);
                    } else if (strcmp(target_user, owner) == 0) {
                        send(client_sock_fd, "ERROR: Cannot remove owner's access.\n", 38, 0);
                    } else {
                        if (remove_acl_entry(filename, target_user, owner)) {
                            char response[MAX_BUFFER];
                            snprintf(response, sizeof(response), 
                                    "Access removed: '%s' no longer has access to '%s'.\n", 
                                    target_user, filename);
                            send(client_sock_fd, response, strlen(response), 0);
                            
                            sprintf(log_buf, "User '%s' removed access to '%s' for '%s'", 
                                    registered_username, filename, target_user);
                            log_message("INFO", log_buf);
                        } else {
                            send(client_sock_fd, "ERROR: Failed to remove access or user not in ACL.\n", 52, 0);
                        }
                    }
                }
                
            } else if (strncmp(buffer, "INFO ", 5) == 0) {
                // Format: INFO <filename>
                char* filename = buffer + 5;
                
                FileMetadata meta;
                if (!get_file_metadata(filename, &meta)) {
                    send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
                } else {
                    // Check if user has access
                    if (!has_read_access(filename, registered_username)) {
                        send(client_sock_fd, "ERROR: You don't have access to this file.\n", 43, 0);
                        sprintf(log_buf, "User '%s' denied INFO access to '%s'", 
                                registered_username, filename);
                        log_message("WARN", log_buf);
                    } else {
                        char response[MAX_BUFFER * 2];
                        char created_str[30], modified_str[30], accessed_str[30];
                        
                        struct tm* tm_info = localtime(&meta.created_time);
                        strftime(created_str, sizeof(created_str), "%Y-%m-%d %H:%M", tm_info);
                        
                        tm_info = localtime(&meta.last_access_time);
                        strftime(modified_str, sizeof(modified_str), "%Y-%m-%d %H:%M", tm_info);
                        strftime(accessed_str, sizeof(accessed_str), "%Y-%m-%d %H:%M", tm_info);
                        
                        // Build Access list string
                        char access_list[MAX_BUFFER] = "";
                        char acl_copy[MAX_BUFFER];
                        strncpy(acl_copy, meta.acl, sizeof(acl_copy) - 1);
                        acl_copy[sizeof(acl_copy) - 1] = '\0';
                        
                        char* token = strtok(acl_copy, ";");
                        int first = 1;
                        while (token) {
                            char user[100], perms[10];
                            if (sscanf(token, "%99[^:]:%9s", user, perms) == 2) {
                                if (!first) strcat(access_list, ", ");
                                strcat(access_list, user);
                                strcat(access_list, " (");
                                strcat(access_list, perms);
                                strcat(access_list, ")");
                                first = 0;
                            }
                            token = strtok(NULL, ";");
                        }
                        
                        snprintf(response, sizeof(response),
                                "--> File: %s\n"
                                "--> Owner: %s\n"
                                "--> Created: %s\n"
                                "--> Last Modified: %s\n"
                                "--> Size: %d bytes\n"
                                "--> Access: %s\n"
                                "--> Last Accessed: %s by %s\n",
                                meta.filename, meta.owner, created_str, modified_str,
                                meta.size, access_list, accessed_str, meta.last_access_user);
                        
                        send(client_sock_fd, response, strlen(response), 0);
                        
                        sprintf(log_buf, "User '%s' requested INFO for '%s'", 
                                registered_username, filename);
                        log_message("INFO", log_buf);
                    }
                }
                
            } else if (strncmp(buffer, "DELETE ", 7) == 0) {
                char* filename = buffer + 7;
                filename[strcspn(filename, "\n")] = 0;
                char response[MAX_BUFFER];
                
                // Check if user is the owner
                char owner[100];
                if (!get_file_owner(filename, owner)) {
                    send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                } else if (strcmp(owner, registered_username) != 0) {
                    send(client_sock_fd, "ERROR: Only the owner can delete files\n", 40, 0);
                } else {
                    // Find SS and send delete request
                    char ss_ip[INET_ADDRSTRLEN];
                    int ss_port;
                    if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                        // Connect to SS
                        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
                        if (ss_sock >= 0) {
                            struct sockaddr_in ss_addr;
                            memset(&ss_addr, 0, sizeof(ss_addr));
                            ss_addr.sin_family = AF_INET;
                            ss_addr.sin_port = htons(ss_port);
                            inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
                            
                            if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) == 0) {
                                char delete_cmd[MAX_BUFFER];
                                snprintf(delete_cmd, sizeof(delete_cmd), "DELETE %s\n", filename);
                                send(ss_sock, delete_cmd, strlen(delete_cmd), 0);
                                
                                char ss_response[MAX_BUFFER];
                                ssize_t bytes = read(ss_sock, ss_response, sizeof(ss_response) - 1);
                                if (bytes > 0) {
                                    ss_response[bytes] = '\0';
                                    if (strncmp(ss_response, "DELETE_OK", 9) == 0) {
                                        // Remove from files.dat
                                        pthread_mutex_lock(&file_list_mutex);
                                        FILE* file = fopen("files.dat", "r");
                                        if (file) {
                                            char (*lines)[MAX_BUFFER] = malloc(1000 * sizeof(*lines));
                                            int line_count = 0;
                                            while (fgets(lines[line_count], MAX_BUFFER, file) && line_count < 1000) {
                                                char stored_filename[256];
                                                sscanf(lines[line_count], "%255[^,]", stored_filename);
                                                if (strcmp(stored_filename, filename) != 0) {
                                                    line_count++;
                                                }
                                            }
                                            fclose(file);
                                            
                                            file = fopen("files.dat", "w");
                                            if (file) {
                                                for (int i = 0; i < line_count; i++) {
                                                    fprintf(file, "%s", lines[i]);
                                                }
                                                fclose(file);
                                            }
                                            free(lines);
                                        }
                                        pthread_mutex_unlock(&file_list_mutex);
                                        
                                        snprintf(response, sizeof(response), "File '%s' deleted successfully!\n", filename);
                                        send(client_sock_fd, response, strlen(response), 0);
                                        
                                        sprintf(log_buf, "User '%s' deleted file '%s'", registered_username, filename);
                                        log_message("INFO", log_buf);
                                    } else {
                                        send(client_sock_fd, ss_response, bytes, 0);
                                    }
                                }
                                close(ss_sock);
                            } else {
                                send(client_sock_fd, "ERROR: Cannot connect to storage server\n", 40, 0);
                            }
                        }
                    } else {
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                    }
                }
                
            } else if (strncmp(buffer, "UNDO ", 5) == 0 || strncmp(buffer, "STREAM ", 7) == 0) {
                // UNDO <filename> or STREAM <filename>
                char command[10], filename[256];
                char response[MAX_BUFFER];
                sscanf(buffer, "%s %s", command, filename);
                
                // Check read access for STREAM, write access for UNDO
                int has_access = 0;
                if (strcmp(command, "STREAM") == 0) {
                    has_access = has_read_access(filename, registered_username);
                } else {
                    has_access = has_write_access(filename, registered_username);
                }
                
                if (!has_access) {
                    send(client_sock_fd, "ERROR: Access denied\n", 21, 0);
                } else {
                    // Find SS and return connection info
                    char ss_ip[INET_ADDRSTRLEN];
                    int ss_port;
                    if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                        snprintf(response, sizeof(response), "%s_INFO %s %d\n", command, ss_ip, ss_port);
                        send(client_sock_fd, response, strlen(response), 0);
                        
                        sprintf(log_buf, "User '%s' requesting %s for '%s'", 
                                registered_username, command, filename);
                        log_message("INFO", log_buf);
                    } else {
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                    }
                }
                
            } else if (strncmp(buffer, "EXEC ", 5) == 0) {
                char* filename = buffer + 5;
                filename[strcspn(filename, "\n")] = 0;
                
                // Check read access
                if (!has_read_access(filename, registered_username)) {
                    send(client_sock_fd, "ERROR: Access denied\n", 21, 0);
                } else {
                    // Find SS and get file content
                    char ss_ip[INET_ADDRSTRLEN];
                    int ss_port;
                    if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                        // Connect to SS to get file content
                        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
                        if (ss_sock >= 0) {
                            struct sockaddr_in ss_addr;
                            memset(&ss_addr, 0, sizeof(ss_addr));
                            ss_addr.sin_family = AF_INET;
                            ss_addr.sin_port = htons(ss_port);
                            inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
                            
                            if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) == 0) {
                                char read_cmd[MAX_BUFFER];
                                snprintf(read_cmd, sizeof(read_cmd), "READ %s\n", filename);
                                send(ss_sock, read_cmd, strlen(read_cmd), 0);
                                
                                char file_content[MAX_BUFFER * 10] = {0};
                                char temp[MAX_BUFFER];
                                ssize_t bytes;
                                int first_read = 1;
                                while ((bytes = read(ss_sock, temp, sizeof(temp) - 1)) > 0) {
                                    temp[bytes] = '\0';
                                    
                                    // Skip READ_OK on first read
                                    if (first_read && strncmp(temp, "READ_OK\n", 8) == 0) {
                                        first_read = 0;
                                        // Skip the READ_OK line and continue with content
                                        char* content_start = temp + 8;
                                        if (strlen(content_start) > 0) {
                                            strcat(file_content, content_start);
                                        }
                                        continue;
                                    }
                                    first_read = 0;
                                    
                                    if (strstr(temp, "END_OF_FILE")) {
                                        char* end_pos = strstr(temp, "\nEND_OF_FILE");
                                        if (end_pos) *end_pos = '\0';
                                        strcat(file_content, temp);
                                        break;
                                    }
                                    strcat(file_content, temp);
                                }
                                close(ss_sock);
                                
                                // Remove trailing newlines/spaces from file content
                                int len = strlen(file_content);
                                while (len > 0 && (file_content[len-1] == '\n' || file_content[len-1] == ' ')) {
                                    file_content[--len] = '\0';
                                }
                                
                                // Execute commands on NM and send output to client
                                if (strlen(file_content) > 0) {
                                    FILE* pipe = popen(file_content, "r");
                                    if (pipe) {
                                        char output[MAX_BUFFER];
                                        while (fgets(output, sizeof(output), pipe)) {
                                            send(client_sock_fd, output, strlen(output), 0);
                                        }
                                        pclose(pipe);
                                    } else {
                                        send(client_sock_fd, "ERROR: Failed to execute commands\n", 34, 0);
                                    }
                                } else {
                                    send(client_sock_fd, "ERROR: File is empty\n", 22, 0);
                                }
                                
                                sprintf(log_buf, "User '%s' executed file '%s'", registered_username, filename);
                                log_message("INFO", log_buf);
                            } else {
                                send(client_sock_fd, "ERROR: Cannot connect to storage server\n", 40, 0);
                            }
                        }
                    } else {
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                    }
                }
                
            } else {
                send(client_sock_fd, "ERROR: Unknown command.\n", 23, 0);
            }
        }
    } // end while(read)

    // --- Client Disconnected ---
    if (bytes_read == 0) {
        sprintf(log_buf, "Client '%s' (Socket %d) disconnected.", 
                is_authenticated ? registered_username : "UNREGISTERED", 
                client_sock_fd);
        log_message("INFO", log_buf);
    } else if (bytes_read < 0) {
        sprintf(log_buf, "Read error from socket %d. Closing.", client_sock_fd);
        log_message("ERROR", log_buf);
    }

    close(client_sock_fd); // Clean up the socket
    return NULL;
}

// Graceful termination handler
void handle_sigint(int sig __attribute__((unused))) {
    log_message("INFO", "SIGINT received. Shutting down Name Server gracefully.");
    server_running = 0;
    
    // This is a common trick to unblock the `accept()` call.
    // By closing the socket, `accept()` will fail with an error,
    // which breaks the `while(server_running)` loop.
    close(server_sock_fd);
}

int main() {
    struct sockaddr_in nm_addr, client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    
    // Register the signal handler for graceful termination (Ctrl+C)
    signal(SIGINT, handle_sigint);

    // --- 1. Create Socket ---
    server_sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_sock_fd < 0) {
        log_message("ERROR", "Could not create socket");
        exit(EXIT_FAILURE);
    }

    // This option allows the server to restart quickly
    int opt = 1;
    setsockopt(server_sock_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // --- 2. Bind Socket to Address and Port ---
    memset(&nm_addr, 0, sizeof(nm_addr)); 
    nm_addr.sin_family = AF_INET; 
    nm_addr.sin_addr.s_addr = INADDR_ANY; 
    nm_addr.sin_port = htons(NM_PORT);

    if (bind(server_sock_fd, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        log_message("ERROR", "Bind failed");
        exit(EXIT_FAILURE);
    }

    // --- 3. Listen for Connections ---
    if (listen(server_sock_fd, MAX_CONNECTIONS) < 0) {
        log_message("ERROR", "Listen failed");
        exit(EXIT_FAILURE);
    }

    char log_buf[100];
    sprintf(log_buf, "Name Server listening on port %d", NM_PORT);
    log_message("INFO", log_buf);

    // --- 4. Accept Connections Loop ---
    while (server_running) {
        int* client_sock_fd_ptr = malloc(sizeof(int));
        if (!client_sock_fd_ptr) {
            log_message("ERROR", "Failed to allocate memory for client socket");
            continue;
        }

        *client_sock_fd_ptr = accept(server_sock_fd, (struct sockaddr*)&client_addr, &client_addr_len);
        
        if (*client_sock_fd_ptr < 0) {
            if (server_running) { 
                log_message("ERROR", "Accept failed");
            }
            free(client_sock_fd_ptr);
            continue; 
        }

        // --- Connection Accepted ---
        char client_ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, client_ip, INET_ADDRSTRLEN);
        sprintf(log_buf, "Accepted connection from %s:%d", 
                client_ip, ntohs(client_addr.sin_port));
        log_message("INFO", log_buf);

        // --- Create a new thread to handle this client ---
        pthread_t thread_id;
        if (pthread_create(&thread_id, NULL, handle_connection, (void*)client_sock_fd_ptr) != 0) {
            log_message("ERROR", "Failed to create thread");
            close(*client_sock_fd_ptr);
            free(client_sock_fd_ptr);
        }
        pthread_detach(thread_id); // We don't need to join threads
    }

    log_message("INFO", "Name Server shutdown complete.");
    return 0;
}
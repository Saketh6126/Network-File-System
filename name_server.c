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
// Format: filename,ss_port1,ss_port2,owner,created_time,word_count,char_count
void add_file_to_persistence(const char* filename, int ss_port1, int ss_port2, const char* owner) {
    pthread_mutex_lock(&file_list_mutex); // Lock before writing

    FILE* file = fopen("files.dat", "a");
    if (file == NULL) {
        log_message("ERROR", "Could not open files.dat for appending");
        pthread_mutex_unlock(&file_list_mutex);
        return;
    }
    
    long current_time = time(NULL);
    
    // As per project spec, we often need replicas. We'll store two.
    // If only one SS is available, ss_port2 will be -1.
    if (ss_port2 == -1) {
        fprintf(file, "%s,%d,%s,%ld,0,0\n", filename, ss_port1, owner, current_time);
    } else {
        // We store both assigned ports
        fprintf(file, "%s,%d,%d,%s,%ld,0,0\n", filename, ss_port1, ss_port2, owner, current_time);
    }
    fclose(file);
    
    pthread_mutex_unlock(&file_list_mutex); // Unlock after writing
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
        // Old format: filename,port1,port2,owner,timestamp (4 commas)
        // OR: filename,port1,owner,timestamp (3 commas)
        // New format: filename,port1,port2,owner,timestamp,words,chars (6 commas)
        // OR: filename,port1,owner,timestamp,words,chars (5 commas)
        
        char filename_buf[256] = "";
        char port1_buf[20] = "";
        char port2_buf[20] = "";
        char owner_buf[100] = "";
        long created_time = modified_time;
        int has_port2 = 0;
        
        int parsed_ok = 0;
        
        if (comma_count == 4 || comma_count == 6) {
            // Has port2: filename,port1,port2,owner,timestamp[,words,chars]
            int n = sscanf(temp, "%255[^,],%19[^,],%19[^,],%99[^,],%ld",
                   filename_buf, port1_buf, port2_buf, owner_buf, &created_time);
            has_port2 = 1;
            parsed_ok = (n >= 5);
            snprintf(log_buf, sizeof(log_buf), "Parsed with port2: n=%d, fn=%s, p1=%s, p2=%s, own=%s, time=%ld", 
                     n, filename_buf, port1_buf, port2_buf, owner_buf, created_time);
            log_message("DEBUG", log_buf);
        } else if (comma_count == 3 || comma_count == 5) {
            // No port2: filename,port1,owner,timestamp[,words,chars]
            int n = sscanf(temp, "%255[^,],%19[^,],%99[^,],%ld",
                   filename_buf, port1_buf, owner_buf, &created_time);
            has_port2 = 0;
            parsed_ok = (n >= 4);
            snprintf(log_buf, sizeof(log_buf), "Parsed without port2: n=%d, fn=%s, p1=%s, own=%s, time=%ld", 
                     n, filename_buf, port1_buf, owner_buf, created_time);
            log_message("DEBUG", log_buf);
        } else {
            // Unknown format, skip update
            snprintf(log_buf, sizeof(log_buf), "Unknown format with %d commas", comma_count);
            log_message("ERROR", log_buf);
            pthread_mutex_unlock(&file_list_mutex);
            return;
        }
        
        if (!parsed_ok) {
            log_message("ERROR", "Failed to parse line");
            pthread_mutex_unlock(&file_list_mutex);
            return;
        }
        
        log_message("DEBUG", "About to reconstruct line");
        
        // Reconstruct line with updated stats
        int snprintf_result = 0;
        if (has_port2) {
            snprintf_result = snprintf(lines[found_idx], MAX_BUFFER, "%s,%s,%s,%s,%ld,%d,%d",
                    filename_buf, port1_buf, port2_buf, owner_buf, 
                    modified_time, word_count, char_count);
        } else {
            snprintf_result = snprintf(lines[found_idx], MAX_BUFFER, "%s,%s,%s,%ld,%d,%d",
                    filename_buf, port1_buf, owner_buf, 
                    modified_time, word_count, char_count);
        }
        
        snprintf(log_buf, sizeof(log_buf), "snprintf result: %d, new line: %s", snprintf_result, lines[found_idx]);
        log_message("DEBUG", log_buf);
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

                        // Parse: filename,ss_port1[,ss_port2],owner,timestamp,word_count,char_count
                        char* filename = strtok(temp_line, ",");
                        char* port1_str = strtok(NULL, ",");
                        char* next_token = strtok(NULL, ",");

                        if (filename == NULL || port1_str == NULL) {
                            continue;
                        }
                        
                        // Determine if next token is port2 or owner
                        char owner[100] = "unknown";
                        long modified_time = time(NULL);
                        int word_count = 0;
                        int char_count = 0;
                        
                        if (next_token) {
                            if (atoi(next_token) > 1000) {
                                // It's port2, skip it
                                next_token = strtok(NULL, ",");
                            }
                            // Now it should be owner
                            if (next_token) strcpy(owner, next_token);
                            
                            // Get timestamp
                            next_token = strtok(NULL, ",");
                            if (next_token) modified_time = atol(next_token);
                            
                            // Get word count
                            next_token = strtok(NULL, ",");
                            if (next_token) word_count = atoi(next_token);
                            
                            // Get char count
                            next_token = strtok(NULL, ",");
                            if (next_token) char_count = atoi(next_token);
                        }
                        
                        has_files = 1;
                        
                        if (show_details) {
                            // Format time
                            char time_str[20];
                            struct tm* tm_info = localtime(&modified_time);
                            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", tm_info);
                            
                            char detail_line[MAX_BUFFER];
                            snprintf(detail_line, sizeof(detail_line), 
                                    "| %-12s | %7d | %7d | %-18s | %-13s |\n",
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
                        // Get SS for this file using round-robin
                        int ss_port1 = get_available_storage_server();
                        int ss_port2 = -1;
                    
                    // Check if we have at least one SS
                    if (ss_port1 == -1) {
                        send(client_sock_fd, "ERROR: No Storage Servers available.\n", 36, 0);
                    } else {
                        // Check if we have more than one SS for replication
                        pthread_mutex_lock(&ss_list_mutex);
                        int ss_count = num_storage_servers;
                        const char* ss_ip1 = NULL;
                        const char* ss_ip2 = NULL;
                        
                        // Find IP for first SS
                        for (int i = 0; i < num_storage_servers; i++) {
                            if (ss_list[i].port == ss_port1) {
                                ss_ip1 = ss_list[i].ip;
                                break;
                            }
                        }
                        pthread_mutex_unlock(&ss_list_mutex);
                        
                        if (ss_count > 1) {
                            // Get a second server (different from first)
                            ss_port2 = get_available_storage_server();
                            // Make sure we don't replicate to the same server
                            if (ss_port2 == ss_port1 && ss_count > 1) {
                                // Try one more time to get a different server
                                ss_port2 = get_available_storage_server();
                            }
                            // If still same, don't replicate
                            if (ss_port2 == ss_port1) {
                                ss_port2 = -1;
                            }
                        }
                        
                        add_file_to_persistence(filename, ss_port1, ss_port2, registered_username);
                        
                        // Forward CREATE to Storage Server(s)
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
                        }
                        
                        // Forward CREATE to replica SS if exists
                        if (ss_port2 != -1) {
                            pthread_mutex_lock(&ss_list_mutex);
                            const char* ss_ip2_temp = NULL;
                            for (int i = 0; i < num_storage_servers; i++) {
                                if (ss_list[i].port == ss_port2) {
                                    ss_ip2_temp = ss_list[i].ip;
                                    break;
                                }
                            }
                            pthread_mutex_unlock(&ss_list_mutex);
                            
                            if (ss_ip2_temp) {
                                int ss_sock2 = socket(AF_INET, SOCK_STREAM, 0);
                                if (ss_sock2 >= 0) {
                                    struct sockaddr_in ss_addr2;
                                    memset(&ss_addr2, 0, sizeof(ss_addr2));
                                    ss_addr2.sin_family = AF_INET;
                                    ss_addr2.sin_port = htons(ss_port2);
                                    inet_pton(AF_INET, ss_ip2_temp, &ss_addr2.sin_addr);
                                    
                                    if (connect(ss_sock2, (struct sockaddr*)&ss_addr2, sizeof(ss_addr2)) == 0) {
                                        char create_cmd[MAX_BUFFER];
                                        snprintf(create_cmd, sizeof(create_cmd), "CREATE %s %s\n", 
                                                filename, registered_username);
                                        send(ss_sock2, create_cmd, strlen(create_cmd), 0);
                                        
                                        char ack[100];
                                        read(ss_sock2, ack, sizeof(ack));
                                    }
                                    close(ss_sock2);
                                }
                            }
                        }
                        
                        if (ss_port2 == -1) {
                            sprintf(log_buf, "User '%s' created file '%s' (assigned to SS %d)", 
                                registered_username, filename, ss_port1);
                        } else {
                            sprintf(log_buf, "User '%s' created file '%s' (assigned to SS %d, %d)", 
                                registered_username, filename, ss_port1, ss_port2);
                        }
                        log_message("INFO", log_buf);
                        
                        char response[100];
                        sprintf(response, "File '%s' created successfully.\n", filename);
                        send(client_sock_fd, response, strlen(response), 0);
                    }
                    }
                }
            } else if (strncmp(buffer, "READ ", 5) == 0) {
                char* filename = buffer + 5;
                char ss_ip[INET_ADDRSTRLEN];
                int ss_port;
                
                if (find_file_storage_server(filename, ss_ip, &ss_port)) {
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
                
                if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                    char response[MAX_BUFFER];
                    snprintf(response, sizeof(response), "WRITE_INFO %s %d %d\n", ss_ip, ss_port, sentence_idx);
                    send(client_sock_fd, response, strlen(response), 0);
                    
                    sprintf(log_buf, "User '%s' requested WRITE for '%s' -> SS %s:%d (sentence %d)", 
                            registered_username, filename, ss_ip, ss_port, sentence_idx);
                    log_message("INFO", log_buf);
                } else {
                    send(client_sock_fd, "ERROR: File not found.\n", 23, 0);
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
void handle_sigint(int sig) {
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <ctype.h>      // For isspace
#include <arpa/inet.h>  // For inet_pton, htons
#include <sys/socket.h> // For socket, connect
#include <sys/select.h> // For select, fd_set
#include <errno.h>      // For errno, strerror

#include "logger.h"     // Clients can log too, for debugging
#include "error_codes.h" // Universal error code system

// Default values - can be overridden by environment variables or command line
#define DEFAULT_NM_IP "127.0.0.1"
#define DEFAULT_NM_PORT 8080

// Global variables for configurable connection
char NM_IP[256] = DEFAULT_NM_IP;
int NM_PORT = DEFAULT_NM_PORT;
#define MAX_BUFFER 1024

volatile sig_atomic_t client_running = 1;
int nm_sock_fd; // Socket for talking to the Name Server
char current_username[100]; // Store current username for WRITE operations

// Forward declarations
void handle_read_command(char* filename);
void handle_write_command(char* filename, int sentence_idx);
void handle_stream_command(char* filename);
void handle_undo_command(char* filename);
void handle_checkpoint_command(char* filename, char* tag);
void handle_viewcheckpoint_command(char* filename, char* tag);
void handle_revert_command(char* filename, char* tag);
void handle_listcheckpoints_command(char* filename);
void handle_createfolder_command(char* foldername);
void handle_viewfolder_command(char* foldername);
void handle_move_command(char* filename, char* foldername);

// Utility function to trim leading and trailing whitespace
void trim_whitespace(char* str) {
    if (str == NULL || *str == '\0') return;
    
    // Trim leading spaces
    char* start = str;
    while (*start && isspace((unsigned char)*start)) {
        start++;
    }
    
    // Trim trailing spaces
    char* end = start + strlen(start) - 1;
    while (end >= start && isspace((unsigned char)*end)) {
        *end = '\0';
        end--;
    }
    
    // Shift string if we trimmed leading spaces
    if (start != str) {
        memmove(str, start, strlen(start) + 1);
    }
}

void handle_sigint(int sig __attribute__((unused))) {
    log_message("INFO", "SIGINT received. Shutting down client.");
    client_running = 0;
    close(nm_sock_fd);
    printf("\nClient shutdown.\n");
    exit(0);
}

void handle_sigtstp(int sig __attribute__((unused))) {
    log_message("INFO", "SIGTSTP received. Shutting down client.");
    client_running = 0;
    close(nm_sock_fd);
    printf("\nClient shutdown.\n");
    exit(0);
}

// Function to continuously read responses from the server
// This is a simple (and blocking) way to handle it.
void read_server_response() {
    char buffer[MAX_BUFFER * 5];
    ssize_t bytes_read;
    
    bytes_read = read(nm_sock_fd, buffer, sizeof(buffer) - 1);
    
    if (bytes_read > 0) {
        buffer[bytes_read] = '\0';
        // Print directly without wrapper
        printf("%s", buffer);
    } else if (bytes_read == 0) {
        log_message("ERROR", "Server disconnected.");
        printf("ERROR: Connection to server lost.\n");
        client_running = 0;
        close(nm_sock_fd);
    } else {
        // bytes_read < 0 means error
        char err_buf[256];
        snprintf(err_buf, sizeof(err_buf), "Error reading from server: %s", strerror(errno));
        log_message("ERROR", err_buf);
        printf("ERROR: Failed to read from server.\n");
        client_running = 0;
        close(nm_sock_fd);
    }
}

// Function to handle the "order to proceed" (command loop)
void command_loop(const char* username) {
    char line_buffer[MAX_BUFFER];
    char prompt[256];
    snprintf(prompt, sizeof(prompt), "%s > ", username);

    while (client_running) {
        printf("%s", prompt);
        fflush(stdout); // Make sure prompt appears

        // Wait for user to type a command
        if (fgets(line_buffer, sizeof(line_buffer), stdin) == NULL) {
            if (client_running) {
                log_message("INFO", "Input stream closed (Ctrl+D). Exiting.");
            }
            break; // EOF
        }
        
        if (strlen(line_buffer) <= 1) { // Just newline
            continue; // Empty command
        }

        // Remove trailing newline for parsing
        line_buffer[strcspn(line_buffer, "\n")] = 0;

        // Check for 'exit' command
        if (strcmp(line_buffer, "exit") == 0) {
            log_message("INFO", "'exit' command received. Shutting down.");
            break;
        }

        // Handle special commands that need direct SS connection
        if (strncmp(line_buffer, "READ ", 5) == 0) {
            char* filename = line_buffer + 5;
            trim_whitespace(filename);
            handle_read_command(filename);
            continue;
        }
        
        if (strncmp(line_buffer, "WRITE ", 6) == 0) {
            // Format: WRITE <filename> <sentence_idx>
            char* token = strtok(line_buffer + 6, " ");
            char* filename = token;
            trim_whitespace(filename);
            token = strtok(NULL, " ");
            int sentence_idx = token ? atoi(token) : 0;
            
            handle_write_command(filename, sentence_idx);
            continue;
        }
        
        if (strncmp(line_buffer, "STREAM ", 7) == 0) {
            char* filename = line_buffer + 7;
            trim_whitespace(filename);
            handle_stream_command(filename);
            continue;
        }        
        
        if (strncmp(line_buffer, "UNDO ", 5) == 0) {
            char* filename = line_buffer + 5;
            trim_whitespace(filename);
            handle_undo_command(filename);
            continue;
        }

        // Folder commands
        if (strncmp(line_buffer, "CREATEFOLDER ", 13) == 0) {
            char* foldername = line_buffer + 13;
            trim_whitespace(foldername);
            handle_createfolder_command(foldername);
            continue;
        }
        
        if (strncmp(line_buffer, "VIEWFOLDER ", 11) == 0) {
            char* foldername = line_buffer + 11;
            trim_whitespace(foldername);
            handle_viewfolder_command(foldername);
            continue;
        }
        
        if (strncmp(line_buffer, "MOVE ", 5) == 0) {
            char* token = strtok(line_buffer + 5, " ");
            char* filename = token;
            trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* foldername = token;
            if (foldername) trim_whitespace(foldername);
            handle_move_command(filename, foldername);
            continue;
        }

        // Checkpoint commands
        if (strncmp(line_buffer, "CHECKPOINT ", 11) == 0) {
            char* token = strtok(line_buffer + 11, " ");
            char* filename = token;
            trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* tag = token;
            if (tag) trim_whitespace(tag);
            handle_checkpoint_command(filename, tag);
            continue;
        }

        if (strncmp(line_buffer, "VIEWCHECKPOINT ", 15) == 0) {
            char* token = strtok(line_buffer + 15, " ");
            char* filename = token;
            trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* tag = token;
            if (tag) trim_whitespace(tag);
            handle_viewcheckpoint_command(filename, tag);
            continue;
        }

        if (strncmp(line_buffer, "REVERT ", 7) == 0) {
            char* token = strtok(line_buffer + 7, " ");
            char* filename = token;
            trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* tag = token;
            if (tag) trim_whitespace(tag);
            handle_revert_command(filename, tag);
            continue;
        }

        if (strncmp(line_buffer, "LISTCHECKPOINTS ", 16) == 0) {
            char* filename = line_buffer + 16;
            trim_whitespace(filename);
            handle_listcheckpoints_command(filename);
            continue;
        }

        // Other commands that need parsing
        if (strncmp(line_buffer, "CREATE ", 7) == 0) {
            char* filename = line_buffer + 7;
            trim_whitespace(filename);
            char request[MAX_BUFFER];
            snprintf(request, sizeof(request), "CREATE %s\n", filename);
            ssize_t sent = send(nm_sock_fd, request, strlen(request), 0);
            if (sent < 0) {
                printf("ERROR: Failed to send command to server.\n");
                log_message("ERROR", "Failed to send CREATE command");
                client_running = 0;
                break;
            }
            read_server_response();
            if (!client_running) break;  // Exit if server disconnected
            continue;
        }

        if (strncmp(line_buffer, "DELETE ", 7) == 0) {
            char* filename = line_buffer + 7;
            trim_whitespace(filename);
            char request[MAX_BUFFER];
            snprintf(request, sizeof(request), "DELETE %s\n", filename);
            send(nm_sock_fd, request, strlen(request), 0);
            read_server_response();
            continue;
        }

        if (strncmp(line_buffer, "EXEC ", 5) == 0) {
            char* filename = line_buffer + 5;
            trim_whitespace(filename);
            char request[MAX_BUFFER];
            snprintf(request, sizeof(request), "EXEC %s\n", filename);
            send(nm_sock_fd, request, strlen(request), 0);
            read_server_response();
            continue;
        }

        if (strncmp(line_buffer, "INFO ", 5) == 0) {
            char* filename = line_buffer + 5;
            trim_whitespace(filename);
            char request[MAX_BUFFER];
            snprintf(request, sizeof(request), "INFO %s\n", filename);
            send(nm_sock_fd, request, strlen(request), 0);
            read_server_response();
            continue;
        }

        if (strncmp(line_buffer, "ADDACCESS ", 10) == 0) {
            char* token = strtok(line_buffer + 10, " ");
            char* flag = token;
            if (flag) trim_whitespace(flag);
            token = strtok(NULL, " ");
            char* filename = token;
            if (filename) trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* username_arg = token;
            if (username_arg) trim_whitespace(username_arg);
            
            if (flag && filename && username_arg) {
                char request[MAX_BUFFER];
                snprintf(request, sizeof(request), "ADDACCESS %s %s %s\n", flag, filename, username_arg);
                send(nm_sock_fd, request, strlen(request), 0);
                read_server_response();
            } else {
                printf("ERROR: Usage ADDACCESS -R/-W <file> <user>\n");
            }
            continue;
        }

        if (strncmp(line_buffer, "REMACCESS ", 10) == 0) {
            char* token = strtok(line_buffer + 10, " ");
            char* filename = token;
            if (filename) trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* username_arg = token;
            if (username_arg) trim_whitespace(username_arg);
            
            if (filename && username_arg) {
                char request[MAX_BUFFER];
                snprintf(request, sizeof(request), "REMACCESS %s %s\n", filename, username_arg);
                send(nm_sock_fd, request, strlen(request), 0);
                read_server_response();
            } else {
                printf("ERROR: Usage REMACCESS <file> <user>\n");
            }
            continue;
        }

        if (strncmp(line_buffer, "REQUESTACCESS ", 14) == 0) {
            char* token = strtok(line_buffer + 14, " ");
            char* filename = token;
            if (filename) trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* access_type = token;
            if (access_type) trim_whitespace(access_type);
            
            if (filename && access_type) {
                char request[MAX_BUFFER];
                snprintf(request, sizeof(request), "REQUESTACCESS %s %s\n", filename, access_type);
                send(nm_sock_fd, request, strlen(request), 0);
                read_server_response();
            } else {
                printf("ERROR: Usage REQUESTACCESS <file> <R|W>\n");
            }
            continue;
        }

        if (strncmp(line_buffer, "LISTACCESSREQUESTS ", 19) == 0) {
            char* filename = line_buffer + 19;
            trim_whitespace(filename);
            char request[MAX_BUFFER];
            snprintf(request, sizeof(request), "LISTACCESSREQUESTS %s\n", filename);
            send(nm_sock_fd, request, strlen(request), 0);
            read_server_response();
            continue;
        }

        if (strncmp(line_buffer, "APPROVEREQUEST ", 15) == 0) {
            char* token = strtok(line_buffer + 15, " ");
            char* filename = token;
            if (filename) trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* username_arg = token;
            if (username_arg) trim_whitespace(username_arg);
            token = strtok(NULL, " ");
            char* access_type = token;
            if (access_type) trim_whitespace(access_type);
            
            if (filename && username_arg && access_type) {
                char request[MAX_BUFFER];
                snprintf(request, sizeof(request), "APPROVEREQUEST %s %s %s\n", filename, username_arg, access_type);
                send(nm_sock_fd, request, strlen(request), 0);
                read_server_response();
            } else {
                printf("ERROR: Usage APPROVEREQUEST <file> <user> <R|W>\n");
            }
            continue;
        }

        if (strncmp(line_buffer, "DENYREQUEST ", 12) == 0) {
            char* token = strtok(line_buffer + 12, " ");
            char* filename = token;
            if (filename) trim_whitespace(filename);
            token = strtok(NULL, " ");
            char* username_arg = token;
            if (username_arg) trim_whitespace(username_arg);
            token = strtok(NULL, " ");
            char* access_type = token;
            if (access_type) trim_whitespace(access_type);
            
            if (filename && username_arg && access_type) {
                char request[MAX_BUFFER];
                snprintf(request, sizeof(request), "DENYREQUEST %s %s %s\n", filename, username_arg, access_type);
                send(nm_sock_fd, request, strlen(request), 0);
                read_server_response();
            } else {
                printf("ERROR: Usage DENYREQUEST <file> <user> <R|W>\n");
            }
            continue;
        }

        // LIST and VIEW commands can be sent as-is (no arguments to trim)

        // --- Send Command to Name Server ---
        strcat(line_buffer, "\n"); // Add newline back
        ssize_t bytes_sent = send(nm_sock_fd, line_buffer, strlen(line_buffer), 0);
        if (bytes_sent < 0) {
            log_message("ERROR", "Failed to send command");
            break;
        }

        // --- Wait for a Response ---
        // After sending, we wait for the server's reply.
        read_server_response();

    } // end while(client_running)
}

// Handle READ command - connect to Storage Server directly
void handle_read_command(char* filename) {
    // Request SS info from Name Server
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "READ %s\n", filename);
    send(nm_sock_fd, request, strlen(request), 0);
    
    // Get response from Name Server
    char response[MAX_BUFFER];
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response) - 1);
    if (bytes <= 0) {
        printf("ERROR: Name Server disconnected.\n");
        return;
    }
    response[bytes] = '\0';
    
    // Parse response: READ_INFO <ip> <port>
    if (strncmp(response, "READ_INFO ", 10) != 0) {
        printf("%s", response); // Print error message
        return;
    }
    
    char ss_ip[INET_ADDRSTRLEN];
    int ss_port;
    sscanf(response + 10, "%s %d", ss_ip, &ss_port);
    
    // Connect to Storage Server
    printf("Connecting to Storage Server at %s:%d...\n", ss_ip, ss_port);
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Attempting to connect to SS at %s:%d for READ operation", ss_ip, ss_port);
    log_message("INFO", log_buf);
    
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (ss_sock < 0) {
        printf("ERROR: Cannot create socket to Storage Server.\n");
        log_message("ERROR", "Failed to create socket for SS connection");
        return;
    }
    
    struct sockaddr_in ss_addr;
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(ss_port);
    inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
    
    if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
        printf("ERROR: Cannot connect to Storage Server.\n");
        log_message("ERROR", "Connection to SS failed");
        close(ss_sock);
        return;
    }
    
    printf("Connected successfully to Storage Server!\n");
    log_message("INFO", "Successfully connected to Storage Server for READ");
    
    // Send READ command to Storage Server
    char ss_request[MAX_BUFFER];
    snprintf(ss_request, sizeof(ss_request), "READ %s\n", filename);
    send(ss_sock, ss_request, strlen(ss_request), 0);
    
    // Read and display file content
    char buffer[8192];  // Larger buffer for large files
    printf("\n--- File Content: %s ---\n", filename);
    while ((bytes = read(ss_sock, buffer, sizeof(buffer) - 1)) > 0) {
        buffer[bytes] = '\0';
        
        // Check for end marker
        if (strstr(buffer, "END_OF_FILE")) {
            char* end_pos = strstr(buffer, "\nEND_OF_FILE");
            if (end_pos) {
                *end_pos = '\0';
                printf("%s", buffer);
            }
            break;
        }
        
        printf("%s", buffer);
    }
    printf("\n--- End of File ---\n");
    
    // Close Storage Server connection (but keep Name Server connection alive)
    close(ss_sock);
    log_message("INFO", "Storage Server connection closed, Name Server connection remains active");
}

// Handle WRITE command - connect to Storage Server directly
void handle_write_command(char* filename, int sentence_idx) {
    // Request SS info from Name Server
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "WRITE %s %d\n", filename, sentence_idx);
    send(nm_sock_fd, request, strlen(request), 0);
    
    // Get response from Name Server
    char response[MAX_BUFFER];
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response) - 1);
    if (bytes <= 0) {
        printf("ERROR: Name Server disconnected.\n");
        return;
    }
    response[bytes] = '\0';
    
    // Parse response: WRITE_INFO <ip> <port> <sentence_idx>
    if (strncmp(response, "WRITE_INFO ", 11) != 0) {
        printf("%s", response); // Print error message
        return;
    }
    
    char ss_ip[INET_ADDRSTRLEN];
    int ss_port;
    int actual_idx;
    sscanf(response + 11, "%s %d %d", ss_ip, &ss_port, &actual_idx);
    
    // Connect to Storage Server IMMEDIATELY after receiving SS details
    // printf("Connecting to Storage Server at %s:%d...\n", ss_ip, ss_port);
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Attempting to connect to SS at %s:%d for WRITE operation", ss_ip, ss_port);
    log_message("INFO", log_buf);
    
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (ss_sock < 0) {
        printf("ERROR: Cannot create socket to Storage Server.\n");
        log_message("ERROR", "Failed to create socket for SS connection");
        return;
    }
    
    struct sockaddr_in ss_addr;
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(ss_port);
    inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
    
    if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
        printf("ERROR: Cannot connect to Storage Server.\n");
        log_message("ERROR", "Connection to SS failed");
        close(ss_sock);
        return;
    }
    
    // printf("Connected successfully to Storage Server!\n");
    log_message("INFO", "Successfully connected to Storage Server for WRITE");
    
    // Send WRITE command to Storage Server with username
    char ss_request[MAX_BUFFER];
    snprintf(ss_request, sizeof(ss_request), "WRITE %s %d %s\n", filename, actual_idx, current_username);
    send(ss_sock, ss_request, strlen(ss_request), 0);
    
    // Wait for lock acquisition confirmation
    char lock_response[MAX_BUFFER];
    bytes = read(ss_sock, lock_response, sizeof(lock_response) - 1);
    if (bytes <= 0) {
        printf("ERROR: Storage Server disconnected.\n");
        close(ss_sock);
        return;
    }
    lock_response[bytes] = '\0';
    
    // Check if lock was acquired
    if (strncmp(lock_response, "LOCK_ACQUIRED", 13) == 0) {
        printf("Lock acquired! You can now edit sentence %d.\n", actual_idx);
        log_message("INFO", "Sentence lock acquired successfully");
    } else if (strncmp(lock_response, "ERROR:", 6) == 0) {
        printf("%s", lock_response);
        close(ss_sock);
        return;
    } else {
        printf("Unexpected response: %s\n", lock_response);
        close(ss_sock);
        return;
    }
    
    // NOW get write instructions from user (lock is held on SS side)
    printf("Enter write operations (format: <word_idx> <words>, type 'ETIRW' to finish):\n");
    char line[MAX_BUFFER];
    
    while (1) {
        if (fgets(line, sizeof(line), stdin) == NULL) {
            // EOF detected - send ETIRW automatically and wait for response
            send(ss_sock, "ETIRW\n", 6, 0);
            
            // Important: Still need to read response from SS
            char ack[100];
            bytes = read(ss_sock, ack, sizeof(ack) - 1);
            if (bytes > 0) {
                ack[bytes] = '\0';
                printf("%s", ack);
            }
            
            close(ss_sock);
            log_message("INFO", "Storage Server connection closed, Name Server connection remains active");
            return; // Exit function early
        }
        
        // Check if user typed "ETIRW" to finish
        if (strcmp(line, "ETIRW\n") == 0 || strcmp(line, "ETIRW") == 0) {
            // Send ETIRW marker
            send(ss_sock, "ETIRW\n", 6, 0);
            break;
        }
        
        // Send each line immediately to SS
        send(ss_sock, line, strlen(line), 0);
        
        // Check for immediate error response (e.g., word index out of bounds)
        // Use non-blocking read with timeout to check if server sent error
        fd_set read_fds;
        struct timeval tv;
        FD_ZERO(&read_fds);
        FD_SET(ss_sock, &read_fds);
        tv.tv_sec = 0;
        tv.tv_usec = 100000; // 100ms timeout
        
        int select_result = select(ss_sock + 1, &read_fds, NULL, NULL, &tv);
        if (select_result > 0) {
            // Data available to read - likely an error message
            char error_response[MAX_BUFFER];
            ssize_t err_bytes = read(ss_sock, error_response, sizeof(error_response) - 1);
            if (err_bytes > 0) {
                error_response[err_bytes] = '\0';
                // Only print if it's an error (not empty or write success)
                if (strstr(error_response, "ERROR") != NULL) {
                    printf("%s", error_response);
                }
            }
        }
    }
    
    // Get response from Storage Server (only if ETIRW was typed manually)
    char ack[100];
    bytes = read(ss_sock, ack, sizeof(ack) - 1);
    if (bytes > 0) {
        ack[bytes] = '\0';
        printf("%s", ack);
    }
    
    // Close Storage Server connection (but keep Name Server connection alive)
    close(ss_sock);
    log_message("INFO", "Storage Server connection closed, Name Server connection remains active");
}

// Handle STREAM command - connect to Storage Server and display word-by-word
void handle_stream_command(char* filename) {
    // Request SS info from Name Server
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "STREAM %s\n", filename);
    send(nm_sock_fd, request, strlen(request), 0);
    
    // Get response from Name Server
    char response[MAX_BUFFER];
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response) - 1);
    if (bytes <= 0) {
        printf("ERROR: Name Server disconnected.\n");
        return;
    }
    response[bytes] = '\0';
    
    // Parse response: STREAM_INFO <ip> <port>
    if (strncmp(response, "STREAM_INFO ", 12) != 0) {
        printf("%s", response); // Print error message
        return;
    }
    
    char ss_ip[INET_ADDRSTRLEN];
    int ss_port;
    sscanf(response + 12, "%s %d", ss_ip, &ss_port);
    
    // Connect to Storage Server
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (ss_sock < 0) {
        printf("ERROR: Cannot create socket to Storage Server.\n");
        return;
    }
    
    struct sockaddr_in ss_addr;
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(ss_port);
    inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
    
    if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
        printf("ERROR: Cannot connect to Storage Server.\n");
        close(ss_sock);
        return;
    }
    
    // Send STREAM command to Storage Server
    char ss_request[MAX_BUFFER];
    snprintf(ss_request, sizeof(ss_request), "STREAM %s\n", filename);
    send(ss_sock, ss_request, strlen(ss_request), 0);
    
    // Read and display streamed content
    char buffer[MAX_BUFFER];
    printf("\n--- Streaming: %s ---\n", filename);
    while ((bytes = read(ss_sock, buffer, sizeof(buffer) - 1)) > 0) {
        buffer[bytes] = '\0';
        
        // Check for end marker
        if (strstr(buffer, "END_OF_STREAM")) {
            char* end_pos = strstr(buffer, "\nEND_OF_STREAM");
            if (end_pos) {
                *end_pos = '\0';
                printf("%s", buffer);
            }
            break;
        }
        
        printf("%s", buffer);
        fflush(stdout);
    }
    printf("\n--- End of Stream ---\n");
    
    close(ss_sock);
}

// Handle UNDO command - connect to Storage Server
void handle_undo_command(char* filename) {
    // Request SS info from Name Server
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "UNDO %s\n", filename);
    send(nm_sock_fd, request, strlen(request), 0);
    
    // Get response from Name Server
    char response[MAX_BUFFER];
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response) - 1);
    if (bytes <= 0) {
        printf("ERROR: Name Server disconnected.\n");
        return;
    }
    response[bytes] = '\0';
    
    // Parse response: UNDO_INFO <ip> <port>
    if (strncmp(response, "UNDO_INFO ", 10) != 0) {
        printf("%s", response); // Print error message
        return;
    }
    
    char ss_ip[INET_ADDRSTRLEN];
    int ss_port;
    sscanf(response + 10, "%s %d", ss_ip, &ss_port);
    
    // Connect to Storage Server
    int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (ss_sock < 0) {
        printf("ERROR: Cannot create socket to Storage Server.\n");
        return;
    }
    
    struct sockaddr_in ss_addr;
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(ss_port);
    inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
    
    if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
        printf("ERROR: Cannot connect to Storage Server.\n");
        close(ss_sock);
        return;
    }
    
    // Send UNDO command to Storage Server
    char ss_request[MAX_BUFFER];
    snprintf(ss_request, sizeof(ss_request), "UNDO %s\n", filename);
    send(ss_sock, ss_request, strlen(ss_request), 0);
    
    // Get response
    char buffer[MAX_BUFFER];
    bytes = read(ss_sock, buffer, sizeof(buffer) - 1);
    if (bytes > 0) {
        buffer[bytes] = '\0';
        printf("%s", buffer);
    }
    
    close(ss_sock);
}

// Handle CHECKPOINT command
void handle_checkpoint_command(char* filename, char* tag) {
    char request[MAX_BUFFER]; 
    snprintf(request, sizeof(request), "CHECKPOINT %s %s\n", filename, tag);
    send(nm_sock_fd, request, strlen(request), 0);
    char response[MAX_BUFFER]; 
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response)-1);
    if (bytes <= 0) { 
        printf("ERROR: Name Server disconnected.\n"); 
        return; 
    }
    response[bytes] = '\0';
    if (strncmp(response, "CHECKPOINT_INFO ", 16) != 0) { 
        printf("%s", response); 
        return; 
    }
    char ss_ip[INET_ADDRSTRLEN]; 
    int ss_port; 
    sscanf(response+16, "%s %d", ss_ip, &ss_port);
    int ss = socket(AF_INET, SOCK_STREAM, 0); 
    if (ss<0){ 
        printf("ERROR: Cannot create socket.\n"); 
        return; 
    }
    struct sockaddr_in addr; 
    memset(&addr,0,sizeof(addr)); 
    addr.sin_family=AF_INET; 
    addr.sin_port=htons(ss_port); 
    inet_pton(AF_INET, ss_ip, &addr.sin_addr);
    if (connect(ss,(struct sockaddr*)&addr,sizeof(addr))<0){ 
        printf("ERROR: Cannot connect to Storage Server.\n"); 
        close(ss); 
        return; 
    }
    char ss_req[MAX_BUFFER]; 
    snprintf(ss_req, sizeof(ss_req), "CHECKPOINT %s %s\n", filename, tag); 
    send(ss, ss_req, strlen(ss_req), 0);
    char buf[MAX_BUFFER]; 
    bytes = read(ss, buf, sizeof(buf)-1); 
    if (bytes>0){ 
        buf[bytes]='\0'; 
        printf("%s", buf);
    } 
    close(ss);
}

// Handle VIEWCHECKPOINT command
void handle_viewcheckpoint_command(char* filename, char* tag) {
    char request[MAX_BUFFER]; 
    snprintf(request, sizeof(request), "VIEWCHECKPOINT %s %s\n", filename, tag);
    send(nm_sock_fd, request, strlen(request), 0);
    char response[MAX_BUFFER]; 
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response)-1);
    if (bytes <= 0) { 
        printf("ERROR: Name Server disconnected.\n"); 
        return; 
    }
    response[bytes] = '\0';
    if (strncmp(response, "VIEWCHECKPOINT_INFO ", 20) != 0) { 
        printf("%s", response); 
        return; 
    }
    char ss_ip[INET_ADDRSTRLEN]; 
    int ss_port; 
    sscanf(response+20, "%s %d", ss_ip, &ss_port);
    int ss = socket(AF_INET, SOCK_STREAM, 0); 
    if (ss<0){ 
        printf("ERROR: Cannot create socket.\n"); 
        return; 
    }
    struct sockaddr_in addr; 
    memset(&addr,0,sizeof(addr)); 
    addr.sin_family=AF_INET; 
    addr.sin_port=htons(ss_port); 
    inet_pton(AF_INET, ss_ip, &addr.sin_addr);
    if (connect(ss,(struct sockaddr*)&addr,sizeof(addr))<0){ 
        printf("ERROR: Cannot connect to Storage Server.\n"); 
        close(ss); 
        return; 
    }
    char ss_req[MAX_BUFFER]; 
    snprintf(ss_req, sizeof(ss_req), "VIEWCHECKPOINT %s %s\n", filename, tag); 
    send(ss, ss_req, strlen(ss_req), 0);
    char buffer[MAX_BUFFER]; 
    printf("\n--- Checkpoint Content: %s [%s] ---\n", filename, tag);
    while ((bytes = read(ss, buffer, sizeof(buffer)-1))>0){ 
        buffer[bytes]='\0'; 
        if (strstr(buffer, "END_OF_FILE")){ 
            char* p=strstr(buffer, "\nEND_OF_FILE"); 
            if(p) *p='\0'; 
            printf("%s", buffer); 
            break;
        } 
        printf("%s", buffer);
    } 
    printf("\n--- End ---\n"); 
    close(ss);
}

// Handle REVERT command
void handle_revert_command(char* filename, char* tag) {
    char request[MAX_BUFFER]; 
    snprintf(request, sizeof(request), "REVERT %s %s\n", filename, tag);
    send(nm_sock_fd, request, strlen(request), 0);
    char response[MAX_BUFFER]; 
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response)-1);
    if (bytes <= 0) { 
        printf("ERROR: Name Server disconnected.\n"); 
        return; 
    }
    response[bytes] = '\0';
    if (strncmp(response, "REVERT_INFO ", 12) != 0) { 
        printf("%s", response); 
        return; 
    }
    char ss_ip[INET_ADDRSTRLEN]; 
    int ss_port; 
    sscanf(response+12, "%s %d", ss_ip, &ss_port);
    int ss = socket(AF_INET, SOCK_STREAM, 0); 
    if (ss<0){ 
        printf("ERROR: Cannot create socket.\n"); 
        return; 
    }
    struct sockaddr_in addr; 
    memset(&addr,0,sizeof(addr)); 
    addr.sin_family=AF_INET; 
    addr.sin_port=htons(ss_port); 
    inet_pton(AF_INET, ss_ip, &addr.sin_addr);
    if (connect(ss,(struct sockaddr*)&addr,sizeof(addr))<0){ 
        printf("ERROR: Cannot connect to Storage Server.\n"); 
        close(ss); 
        return; 
    }
    char ss_req[MAX_BUFFER]; 
    snprintf(ss_req, sizeof(ss_req), "REVERT %s %s\n", filename, tag); 
    send(ss, ss_req, strlen(ss_req), 0);
    char buf[MAX_BUFFER]; 
    bytes = read(ss, buf, sizeof(buf)-1); 
    if (bytes>0){ 
        buf[bytes]='\0'; 
        printf("%s", buf);
    } 
    close(ss);
}

// Handle LISTCHECKPOINTS command
void handle_listcheckpoints_command(char* filename) {
    char request[MAX_BUFFER]; 
    snprintf(request, sizeof(request), "LISTCHECKPOINTS %s\n", filename);
    send(nm_sock_fd, request, strlen(request), 0);
    char response[MAX_BUFFER]; 
    ssize_t bytes = read(nm_sock_fd, response, sizeof(response)-1);
    if (bytes <= 0) { 
        printf("ERROR: Name Server disconnected.\n"); 
        return; 
    }
    response[bytes] = '\0';
    if (strncmp(response, "LISTCHECKPOINTS_INFO ", 21) != 0) { 
        printf("%s", response); 
        return; 
    }
    char ss_ip[INET_ADDRSTRLEN]; 
    int ss_port; 
    sscanf(response+21, "%s %d", ss_ip, &ss_port);
    int ss = socket(AF_INET, SOCK_STREAM, 0); 
    if (ss<0){ 
        printf("ERROR: Cannot create socket.\n"); 
        return; 
    }
    struct sockaddr_in addr; 
    memset(&addr,0,sizeof(addr)); 
    addr.sin_family=AF_INET; 
    addr.sin_port=htons(ss_port); 
    inet_pton(AF_INET, ss_ip, &addr.sin_addr);
    if (connect(ss,(struct sockaddr*)&addr,sizeof(addr))<0){ 
        printf("ERROR: Cannot connect to Storage Server.\n"); 
        close(ss); 
        return; 
    }
    char ss_req[MAX_BUFFER]; 
    snprintf(ss_req, sizeof(ss_req), "LISTCHECKPOINTS %s\n", filename); 
    send(ss, ss_req, strlen(ss_req), 0);
    char buf[MAX_BUFFER]; 
    while ((bytes=read(ss, buf, sizeof(buf)-1))>0){ 
        buf[bytes]='\0'; 
        printf("%s", buf); 
        if (bytes < (ssize_t)sizeof(buf)-1) break; 
    }
    close(ss);
}

// Handle CREATEFOLDER command
void handle_createfolder_command(char* foldername) {
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "CREATEFOLDER %s\n", foldername);
    send(nm_sock_fd, request, strlen(request), 0);
    read_server_response();
}

// Handle VIEWFOLDER command
void handle_viewfolder_command(char* foldername) {
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "VIEWFOLDER %s\n", foldername);
    send(nm_sock_fd, request, strlen(request), 0);
    read_server_response();
}

// Handle MOVE command
void handle_move_command(char* filename, char* foldername) {
    if (!foldername) {
        printf("ERROR: MOVE requires both filename and foldername.\n");
        return;
    }
    char request[MAX_BUFFER];
    snprintf(request, sizeof(request), "MOVE %s %s\n", filename, foldername);
    send(nm_sock_fd, request, strlen(request), 0);
    read_server_response();
}

void print_usage(const char* program) {
    printf("Usage: %s [NAME_SERVER_IP] [NAME_SERVER_PORT]\n", program);
    printf("\n");
    printf("Arguments (all optional):\n");
    printf("  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)\n");
    printf("  NAME_SERVER_PORT  Port of Name Server (default: 8080)\n");
    printf("\n");
    printf("Environment Variables:\n");
    printf("  NM_IP    Name Server IP address\n");
    printf("  NM_PORT  Name Server port\n");
    printf("\n");
    printf("Examples:\n");
    printf("  %s                    # Connect to localhost:8080\n", program);
    printf("  %s 192.168.1.100      # Connect to 192.168.1.100:8080\n", program);
    printf("  %s 192.168.1.100 9090 # Connect to 192.168.1.100:9090\n", program);
    printf("  NM_IP=192.168.1.100 %s # Using environment variable\n", program);
}

int main(int argc, char* argv[]) {
    struct sockaddr_in nm_addr;
    char username[100];
    char register_buffer[MAX_BUFFER];

    // Check for help flag
    if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        print_usage(argv[0]);
        return 0;
    }
    
    // Configure Name Server IP and Port from environment or arguments
    char* env_ip = getenv("NM_IP");
    char* env_port = getenv("NM_PORT");
    
    if (env_ip) {
        strncpy(NM_IP, env_ip, sizeof(NM_IP) - 1);
    }
    if (env_port) {
        NM_PORT = atoi(env_port);
    }
    
    // Command line arguments override environment variables
    if (argc >= 2) {
        strncpy(NM_IP, argv[1], sizeof(NM_IP) - 1);
        NM_IP[sizeof(NM_IP) - 1] = '\0';
    }
    if (argc >= 3) {
        NM_PORT = atoi(argv[2]);
    }
    
    printf("Connecting to Name Server at %s:%d\n", NM_IP, NM_PORT);

    signal(SIGINT, handle_sigint);
    signal(SIGTSTP, handle_sigtstp);  // Handle Ctrl+Z

    // --- 1. Create Socket ---
    // This socket will be used for the *entire* connection
    nm_sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (nm_sock_fd < 0) {
        log_message("ERROR", "Could not create socket");
        exit(EXIT_FAILURE);
    }

    // --- 2. Set Name Server Address ---
    memset(&nm_addr, 0, sizeof(nm_addr));
    nm_addr.sin_family = AF_INET;
    nm_addr.sin_port = htons(NM_PORT);
    // Convert IP string to binary
    if (inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr) <= 0) {
        log_message("ERROR", "Invalid server IP");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }

    // --- 3. Connect to Name Server ---
    // Set connection timeout to avoid long waits
    struct timeval timeout;
    timeout.tv_sec = 5;  // 5 second timeout
    timeout.tv_usec = 0;
    setsockopt(nm_sock_fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(nm_sock_fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    
    if (connect(nm_sock_fd, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        char err_msg[256];
        snprintf(err_msg, sizeof(err_msg), "Could not connect to Name Server at %s:%d - %s. Is it running?", 
                 NM_IP, NM_PORT, strerror(errno));
        log_message("ERROR", err_msg);
        printf("\nConnection failed: %s\n", strerror(errno));
        printf("Please check:\n");
        printf("  1. Name Server is running on %s:%d\n", NM_IP, NM_PORT);
        printf("  2. IP address is correct (use 127.0.0.1 for local)\n");
        printf("  3. Firewall allows connections\n\n");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }
    
    log_message("INFO", "Connected to Name Server.");

    // --- 4. Ask for username (as requested) ---
    printf("Enter username: ");
    if (fgets(username, sizeof(username), stdin) == NULL) {
        log_message("ERROR", "Failed to read username");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }
    username[strcspn(username, "\n")] = 0; // Remove newline
    
    // Store username globally for WRITE operations
    strcpy(current_username, username);

    // --- 5. Register username with NM ---
    snprintf(register_buffer, sizeof(register_buffer), "REGISTER_CLIENT %s\n", username);
    
    if (send(nm_sock_fd, register_buffer, strlen(register_buffer), 0) < 0) {
        log_message("ERROR", "Failed to send registration");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }

    // --- 6. Wait for Registration ACK ---
    char ack_buffer[100];
    ssize_t bytes_read = read(nm_sock_fd, ack_buffer, sizeof(ack_buffer) - 1);
    
    if (bytes_read <= 0) {
        log_message("ERROR", "Server disconnected before registration was confirmed.");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }
    ack_buffer[bytes_read] = '\0';
    
    if (strncmp(ack_buffer, "REG_OK", 6) != 0) {
        log_message("ERROR", "Failed to register with Name Server.");
        printf("Server response: %s", ack_buffer);
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }
    
    printf("Welcome, %s!\n", username);
    printf("Available commands:\n");
    printf("  LIST                          - List all users\n");
    printf("  VIEW [-a] [-l]                - List all files (flags: -a=all, -l=details)\n");
    printf("  CREATE <file>                 - Create a new file\n");
    printf("  READ <file>                   - Read file content\n");
    printf("  WRITE <file> <sentence_idx>   - Write to file at sentence/word position\n");
    printf("                                  (type 'ETIRW' on new line to finish)\n");
    printf("  STREAM <file>                 - Stream file content word-by-word\n");
    printf("  UNDO <file>                   - Undo last change to file\n");
    printf("  DELETE <file>                 - Delete a file (owner only)\n");
    printf("  EXEC <file>                   - Execute file content as shell commands\n");
    printf("  INFO <file>                   - Get file information\n");
    printf("  ADDACCESS -R/-W <file> <user> - Grant read/write access\n");
    printf("  REMACCESS <file> <user>       - Remove access\n");
    printf("  CHECKPOINT <file> <tag>       - Save a named checkpoint snapshot\n");
    printf("  LISTCHECKPOINTS <file>        - List available checkpoints\n");
    printf("  VIEWCHECKPOINT <file> <tag>   - View content of a checkpoint\n");
    printf("  REVERT <file> <tag>           - Restore file to a checkpoint\n");
    printf("  CREATEFOLDER <folder>         - Create a folder/subfolder\n");
    printf("  VIEWFOLDER <folder>           - List contents of a folder\n");
    printf("  VIEWFOLDERS [-a] [-l]         - List all folders (flags: -a=all, -l=details)\n");
    printf("  MOVE <file> <folder>          - Move file to a folder\n");
    printf("  REQUESTACCESS <file> <R|W>    - Request read or write access\n");
    printf("  LISTACCESSREQUESTS <file>     - List pending requests (owner)\n");
    printf("  APPROVEREQUEST <file> <user> <R|W> - Owner approves request\n");
    printf("  DENYREQUEST <file> <user> <R|W>    - Owner denies request\n");
    printf("  exit                          - Exit client\n\n");

    // --- 7. Enter command loop ---
    // Now we can start sending commands.
    command_loop(username);

    // --- 8. Cleanup ---
    close(nm_sock_fd);
    log_message("INFO", "Client shutdown complete.");
    return 0;
}
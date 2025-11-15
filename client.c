/*
 * =====================================================================================
 *
 * Filename:  client.c
 *
 * Description:  The User Client.
 * - Connects to the Name Server.
 * - Asks user for username and sends REGISTER_CLIENT.
 * - Enters a command loop to send commands (LIST, CREATE)
 * - Reads and prints responses from the NM.
 *
 * =====================================================================================
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <arpa/inet.h>  // For inet_pton, htons
#include <sys/socket.h> // For socket, connect

#include "logger.h"     // Clients can log too, for debugging

#define NM_IP "127.0.0.1"
#define NM_PORT 8080
#define MAX_BUFFER 1024

volatile sig_atomic_t client_running = 1;
int nm_sock_fd; // Socket for talking to the Name Server
char current_username[100]; // Store current username for WRITE operations

// Forward declarations
void handle_read_command(char* filename);
void handle_write_command(char* filename, int sentence_idx);
void handle_stream_command(char* filename);
void handle_undo_command(char* filename);

void handle_sigint(int sig __attribute__((unused))) {
    log_message("INFO", "SIGINT received. Shutting down client.");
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
    } else {
        log_message("ERROR", "Server disconnected.");
        client_running = 0;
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
            handle_read_command(filename);
            continue;
        }
        
        if (strncmp(line_buffer, "WRITE ", 6) == 0) {
            // Format: WRITE <filename> <sentence_idx>
            char* token = strtok(line_buffer + 6, " ");
            char* filename = token;
            token = strtok(NULL, " ");
            int sentence_idx = token ? atoi(token) : 0;
            
            handle_write_command(filename, sentence_idx);
            continue;
        }
        
        if (strncmp(line_buffer, "STREAM ", 7) == 0) {
            char* filename = line_buffer + 7;
            handle_stream_command(filename);
            continue;
        }
        
        if (strncmp(line_buffer, "UNDO ", 5) == 0) {
            char* filename = line_buffer + 5;
            handle_undo_command(filename);
            continue;
        }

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
    char buffer[MAX_BUFFER];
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

int main() {
    struct sockaddr_in nm_addr;
    char username[100];
    char register_buffer[MAX_BUFFER];

    signal(SIGINT, handle_sigint);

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
    // Convert IP string "127.0.0.1" to binary
    if (inet_pton(AF_INET, NM_IP, &nm_addr.sin_addr) <= 0) {
        log_message("ERROR", "Invalid server IP");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }


    // --- 3. Connect to Name Server ---
    // `connect()` attempts to establish a TCP connection.
    // It's a "blocking" call. It will wait until the
    // server `accept()`s the connection.
    if (connect(nm_sock_fd, (struct sockaddr*)&nm_addr, sizeof(nm_addr)) < 0) {
        log_message("ERROR", "Could not connect to Name Server. Is it running?");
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
    // This is the *first* message we send, as required by the NM.
    snprintf(register_buffer, sizeof(register_buffer), "REGISTER_CLIENT %s\n", username);
    
    if (send(nm_sock_fd, register_buffer, strlen(register_buffer), 0) < 0) {
        log_message("ERROR", "Failed to send registration");
        close(nm_sock_fd);
        exit(EXIT_FAILURE);
    }

    // --- 6. Wait for Registration ACK ---
    // We must wait for the "OK" from the server before continuing.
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
    printf("  exit                          - Exit client\n\n");

    // --- 7. Enter command loop ---
    // Now we can start sending commands.
    command_loop(username);

    // --- 8. Cleanup ---
    close(nm_sock_fd);
    log_message("INFO", "Client shutdown complete.");
    return 0;
}
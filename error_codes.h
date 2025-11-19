/*
 * =====================================================================================
 *
 * Filename:  error_codes.h
 *
 * Description:  Comprehensive Error Code System for Network File System
 *               Universal error codes used across Client, Name Server, and Storage Server
 *
 * =====================================================================================
 */

#ifndef ERROR_CODES_H
#define ERROR_CODES_H

// ===========================
// ERROR CODE DEFINITIONS
// ===========================

// Success Code
#define ERR_SUCCESS                 0

// Authentication & Authorization Errors (1xx)
#define ERR_AUTH_FAILED            101
#define ERR_UNAUTHORIZED_ACCESS    102
#define ERR_PERMISSION_DENIED      103
#define ERR_USER_NOT_FOUND         104
#define ERR_USER_ALREADY_LOGGED    105
#define ERR_SESSION_EXPIRED        106
#define ERR_INVALID_CREDENTIALS    107

// File Operation Errors (2xx)
#define ERR_FILE_NOT_FOUND         201
#define ERR_FILE_ALREADY_EXISTS    202
#define ERR_FILE_LOCKED            203
#define ERR_FILE_READ_ERROR        204
#define ERR_FILE_WRITE_ERROR       205
#define ERR_FILE_DELETE_ERROR      206
#define ERR_FILE_CORRUPTED         207
#define ERR_FILE_TOO_LARGE         208
#define ERR_INVALID_FILENAME       209
#define ERR_FILE_OPEN_ERROR        210

// Folder/Directory Errors (3xx)
#define ERR_FOLDER_NOT_FOUND       301
#define ERR_FOLDER_ALREADY_EXISTS  302
#define ERR_FOLDER_NOT_EMPTY       303
#define ERR_INVALID_PATH           304
#define ERR_FOLDER_CREATE_ERROR    305

// Resource Contention Errors (4xx)
#define ERR_RESOURCE_LOCKED        401
#define ERR_WRITE_LOCK_FAILED      402
#define ERR_READ_LOCK_FAILED       403
#define ERR_LOCK_TIMEOUT           404
#define ERR_CONCURRENT_WRITE       405
#define ERR_SENTENCE_LOCKED        406

// Network & Connection Errors (5xx)
#define ERR_CONNECTION_FAILED      501
#define ERR_CONNECTION_TIMEOUT     502
#define ERR_CONNECTION_LOST        503
#define ERR_NETWORK_ERROR          504
#define ERR_SOCKET_ERROR           505
#define ERR_BIND_FAILED            506
#define ERR_LISTEN_FAILED          507

// Storage Server Errors (6xx)
#define ERR_SS_NOT_AVAILABLE       601
#define ERR_SS_DISCONNECTED        602
#define ERR_SS_FULL                603
#define ERR_SS_INIT_FAILED         604
#define ERR_SS_REGISTRATION_FAILED 605
#define ERR_SS_HEARTBEAT_FAILED    606

// Name Server Errors (7xx)
#define ERR_NM_NOT_AVAILABLE       701
#define ERR_NM_INIT_FAILED         702
#define ERR_NM_DATABASE_ERROR      703
#define ERR_NM_METADATA_CORRUPTED  704

// Command & Protocol Errors (8xx)
#define ERR_INVALID_COMMAND        801
#define ERR_INVALID_SYNTAX         802
#define ERR_MISSING_ARGUMENTS      803
#define ERR_INVALID_ARGUMENT       804
#define ERR_COMMAND_NOT_SUPPORTED  805
#define ERR_PROTOCOL_VIOLATION     806

// System & Resource Errors (9xx)
#define ERR_OUT_OF_MEMORY          901
#define ERR_OUT_OF_DISK_SPACE      902
#define ERR_SYSTEM_OVERLOAD        903
#define ERR_INTERNAL_ERROR         904
#define ERR_UNKNOWN_ERROR          999

// ===========================
// ERROR MESSAGE STRUCTURE
// ===========================

typedef struct {
    int code;
    const char* message;
    const char* description;
} ErrorInfo;

// ===========================
// ERROR MESSAGE MAPPINGS
// ===========================

static const ErrorInfo ERROR_MESSAGES[] = {
    // Success
    {ERR_SUCCESS, "SUCCESS", "Operation completed successfully"},
    
    // Authentication & Authorization (1xx)
    {ERR_AUTH_FAILED, "AUTHENTICATION_FAILED", "Failed to authenticate user"},
    {ERR_UNAUTHORIZED_ACCESS, "UNAUTHORIZED_ACCESS", "You do not have permission to access this resource"},
    {ERR_PERMISSION_DENIED, "PERMISSION_DENIED", "Permission denied for this operation"},
    {ERR_USER_NOT_FOUND, "USER_NOT_FOUND", "User does not exist in the system"},
    {ERR_USER_ALREADY_LOGGED, "USER_ALREADY_LOGGED_IN", "User is already logged in from another client"},
    {ERR_SESSION_EXPIRED, "SESSION_EXPIRED", "Your session has expired, please log in again"},
    {ERR_INVALID_CREDENTIALS, "INVALID_CREDENTIALS", "Invalid username or password"},
    
    // File Operations (2xx)
    {ERR_FILE_NOT_FOUND, "FILE_NOT_FOUND", "The requested file does not exist"},
    {ERR_FILE_ALREADY_EXISTS, "FILE_ALREADY_EXISTS", "A file with this name already exists"},
    {ERR_FILE_LOCKED, "FILE_LOCKED", "File is currently locked by another process"},
    {ERR_FILE_READ_ERROR, "FILE_READ_ERROR", "Error reading from file"},
    {ERR_FILE_WRITE_ERROR, "FILE_WRITE_ERROR", "Error writing to file"},
    {ERR_FILE_DELETE_ERROR, "FILE_DELETE_ERROR", "Error deleting file"},
    {ERR_FILE_CORRUPTED, "FILE_CORRUPTED", "File data is corrupted or invalid"},
    {ERR_FILE_TOO_LARGE, "FILE_TOO_LARGE", "File size exceeds maximum limit"},
    {ERR_INVALID_FILENAME, "INVALID_FILENAME", "Filename contains invalid characters"},
    {ERR_FILE_OPEN_ERROR, "FILE_OPEN_ERROR", "Unable to open file"},
    
    // Folder/Directory (3xx)
    {ERR_FOLDER_NOT_FOUND, "FOLDER_NOT_FOUND", "The requested folder does not exist"},
    {ERR_FOLDER_ALREADY_EXISTS, "FOLDER_ALREADY_EXISTS", "A folder with this name already exists"},
    {ERR_FOLDER_NOT_EMPTY, "FOLDER_NOT_EMPTY", "Cannot delete non-empty folder"},
    {ERR_INVALID_PATH, "INVALID_PATH", "The specified path is invalid"},
    {ERR_FOLDER_CREATE_ERROR, "FOLDER_CREATE_ERROR", "Error creating folder"},
    
    // Resource Contention (4xx)
    {ERR_RESOURCE_LOCKED, "RESOURCE_LOCKED", "Resource is currently locked by another user"},
    {ERR_WRITE_LOCK_FAILED, "WRITE_LOCK_FAILED", "Failed to acquire write lock on resource"},
    {ERR_READ_LOCK_FAILED, "READ_LOCK_FAILED", "Failed to acquire read lock on resource"},
    {ERR_LOCK_TIMEOUT, "LOCK_TIMEOUT", "Timeout waiting for resource lock"},
    {ERR_CONCURRENT_WRITE, "CONCURRENT_WRITE_CONFLICT", "Concurrent write detected, operation aborted"},
    {ERR_SENTENCE_LOCKED, "SENTENCE_LOCKED", "Sentence is locked by another user"},
    
    // Network & Connection (5xx)
    {ERR_CONNECTION_FAILED, "CONNECTION_FAILED", "Failed to establish connection"},
    {ERR_CONNECTION_TIMEOUT, "CONNECTION_TIMEOUT", "Connection attempt timed out"},
    {ERR_CONNECTION_LOST, "CONNECTION_LOST", "Connection to server lost"},
    {ERR_NETWORK_ERROR, "NETWORK_ERROR", "Network communication error occurred"},
    {ERR_SOCKET_ERROR, "SOCKET_ERROR", "Socket operation failed"},
    {ERR_BIND_FAILED, "BIND_FAILED", "Failed to bind socket to address"},
    {ERR_LISTEN_FAILED, "LISTEN_FAILED", "Failed to listen on socket"},
    
    // Storage Server (6xx)
    {ERR_SS_NOT_AVAILABLE, "STORAGE_SERVER_UNAVAILABLE", "No storage servers are currently available"},
    {ERR_SS_DISCONNECTED, "STORAGE_SERVER_DISCONNECTED", "Storage server connection lost"},
    {ERR_SS_FULL, "STORAGE_SERVER_FULL", "Storage server has reached capacity"},
    {ERR_SS_INIT_FAILED, "STORAGE_SERVER_INIT_FAILED", "Storage server initialization failed"},
    {ERR_SS_REGISTRATION_FAILED, "STORAGE_SERVER_REGISTRATION_FAILED", "Failed to register with name server"},
    {ERR_SS_HEARTBEAT_FAILED, "STORAGE_SERVER_HEARTBEAT_FAILED", "Storage server heartbeat check failed"},
    
    // Name Server (7xx)
    {ERR_NM_NOT_AVAILABLE, "NAME_SERVER_UNAVAILABLE", "Name server is not available"},
    {ERR_NM_INIT_FAILED, "NAME_SERVER_INIT_FAILED", "Name server initialization failed"},
    {ERR_NM_DATABASE_ERROR, "NAME_SERVER_DATABASE_ERROR", "Name server database error"},
    {ERR_NM_METADATA_CORRUPTED, "NAME_SERVER_METADATA_CORRUPTED", "File metadata is corrupted"},
    
    // Command & Protocol (8xx)
    {ERR_INVALID_COMMAND, "INVALID_COMMAND", "Command is not recognized"},
    {ERR_INVALID_SYNTAX, "INVALID_SYNTAX", "Command syntax is incorrect"},
    {ERR_MISSING_ARGUMENTS, "MISSING_ARGUMENTS", "Required arguments are missing"},
    {ERR_INVALID_ARGUMENT, "INVALID_ARGUMENT", "One or more arguments are invalid"},
    {ERR_COMMAND_NOT_SUPPORTED, "COMMAND_NOT_SUPPORTED", "This command is not supported"},
    {ERR_PROTOCOL_VIOLATION, "PROTOCOL_VIOLATION", "Protocol violation detected"},
    
    // System & Resources (9xx)
    {ERR_OUT_OF_MEMORY, "OUT_OF_MEMORY", "System is out of memory"},
    {ERR_OUT_OF_DISK_SPACE, "OUT_OF_DISK_SPACE", "Storage device is out of space"},
    {ERR_SYSTEM_OVERLOAD, "SYSTEM_OVERLOAD", "System is currently overloaded"},
    {ERR_INTERNAL_ERROR, "INTERNAL_ERROR", "An internal system error occurred"},
    {ERR_UNKNOWN_ERROR, "UNKNOWN_ERROR", "An unknown error occurred"},
    
    // Sentinel
    {-1, NULL, NULL}
};

// ===========================
// HELPER FUNCTIONS
// ===========================

// Get error message from error code
static inline const char* get_error_message(int error_code) {
    for (int i = 0; ERROR_MESSAGES[i].message != NULL; i++) {
        if (ERROR_MESSAGES[i].code == error_code) {
            return ERROR_MESSAGES[i].message;
        }
    }
    return "UNKNOWN_ERROR";
}

// Get error description from error code
static inline const char* get_error_description(int error_code) {
    for (int i = 0; ERROR_MESSAGES[i].description != NULL; i++) {
        if (ERROR_MESSAGES[i].code == error_code) {
            return ERROR_MESSAGES[i].description;
        }
    }
    return "An unknown error occurred";
}

// Format complete error message
static inline void format_error_message(char* buffer, size_t size, int error_code, const char* context) {
    const char* msg = get_error_message(error_code);
    const char* desc = get_error_description(error_code);
    
    if (context && strlen(context) > 0) {
        snprintf(buffer, size, "ERROR [%d] %s: %s - %s", error_code, msg, desc, context);
    } else {
        snprintf(buffer, size, "ERROR [%d] %s: %s", error_code, msg, desc);
    }
}

// Send error to client with proper formatting
static inline void send_error(int socket_fd, int error_code, const char* context) {
    char error_buffer[1024];
    format_error_message(error_buffer, sizeof(error_buffer), error_code, context);
    strcat(error_buffer, "\n");
    send(socket_fd, error_buffer, strlen(error_buffer), 0);
}

// Check if error code is in a specific category
static inline int is_auth_error(int code) { return code >= 101 && code <= 199; }
static inline int is_file_error(int code) { return code >= 201 && code <= 299; }
static inline int is_folder_error(int code) { return code >= 301 && code <= 399; }
static inline int is_lock_error(int code) { return code >= 401 && code <= 499; }
static inline int is_network_error(int code) { return code >= 501 && code <= 599; }
static inline int is_server_error(int code) { return code >= 601 && code <= 799; }
static inline int is_command_error(int code) { return code >= 801 && code <= 899; }
static inline int is_system_error(int code) { return code >= 901 && code <= 999; }

#endif // ERROR_CODES_H

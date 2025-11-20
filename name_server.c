#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>     // For read, write, close
#include <signal.h>
#include <arpa/inet.h>  // For inet_ntop, htons, etc.
#include <sys/socket.h> // For socket, bind, listen, accept
#include <pthread.h>    // For handling multiple clients
#include "logger.h"     // Our logging function
#include "error_codes.h" // Universal error code system

// Default port - can be overridden by command line or environment
#define DEFAULT_NM_PORT 8080
int NM_PORT = DEFAULT_NM_PORT;
#define MAX_CONNECTIONS 20
#define MAX_BUFFER 2048
#define MAX_STORAGE_SERVERS 10

// --- Globals for Persistence and State ---

// We need locks (mutexes) to prevent two threads from
// writing to our lists or files at the exact same time.
pthread_mutex_t user_list_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t file_list_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t ss_list_mutex = PTHREAD_MUTEX_INITIALIZER;

// ==================== Access Request Feature (Bonus) ====================
// A simple in-memory + persisted list of access requests.
// Each request: filename, requesting user, requested access type (R or W)

typedef struct {
    char filename[256];
    char username[100];
    char type; // 'R' or 'W'
} AccessRequest;

#define MAX_ACCESS_REQUESTS 1000
static AccessRequest access_requests[MAX_ACCESS_REQUESTS];
static int access_request_count = 0;
static pthread_mutex_t access_requests_mutex = PTHREAD_MUTEX_INITIALIZER;

// Persist to requests.dat (one line per request: filename,user,type)
static void save_access_requests() {
    pthread_mutex_lock(&access_requests_mutex);
    FILE *f = fopen("requests.dat", "w");
    if (!f) { pthread_mutex_unlock(&access_requests_mutex); return; }
    for (int i = 0; i < access_request_count; ++i) {
        fprintf(f, "%s,%s,%c\n", access_requests[i].filename, access_requests[i].username, access_requests[i].type);
    }
    fclose(f);
    pthread_mutex_unlock(&access_requests_mutex);
}

static void load_access_requests() {
    pthread_mutex_lock(&access_requests_mutex);
    access_request_count = 0;
    FILE *f = fopen("requests.dat", "r");
    if (!f) { pthread_mutex_unlock(&access_requests_mutex); return; }
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), f) && access_request_count < MAX_ACCESS_REQUESTS) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) == 0) continue;
        char fn[256], user[100]; char type_char='R';
        if (sscanf(line, "%255[^,],%99[^,],%c", fn, user, &type_char) == 3) {
            strncpy(access_requests[access_request_count].filename, fn, sizeof(access_requests[access_request_count].filename)-1);
            access_requests[access_request_count].filename[sizeof(access_requests[access_request_count].filename)-1]='\0';
            strncpy(access_requests[access_request_count].username, user, sizeof(access_requests[access_request_count].username)-1);
            access_requests[access_request_count].username[sizeof(access_requests[access_request_count].username)-1]='\0';
            access_requests[access_request_count].type = (type_char=='W') ? 'W' : 'R';
            access_request_count++;
        }
    }
    fclose(f);
    pthread_mutex_unlock(&access_requests_mutex);
}

static int add_access_request(const char *filename, const char *username, char type) {
    pthread_mutex_lock(&access_requests_mutex);
    // Prevent duplicates
    for (int i=0;i<access_request_count;i++) {
        if (strcmp(access_requests[i].filename, filename)==0 &&
            strcmp(access_requests[i].username, username)==0 &&
            access_requests[i].type == type) {
            pthread_mutex_unlock(&access_requests_mutex);
            return 0; // Duplicate
        }
    }
    if (access_request_count >= MAX_ACCESS_REQUESTS) { pthread_mutex_unlock(&access_requests_mutex); return 0; }
    strncpy(access_requests[access_request_count].filename, filename, sizeof(access_requests[access_request_count].filename)-1);
    access_requests[access_request_count].filename[sizeof(access_requests[access_request_count].filename)-1]='\0';
    strncpy(access_requests[access_request_count].username, username, sizeof(access_requests[access_request_count].username)-1);
    access_requests[access_request_count].username[sizeof(access_requests[access_request_count].username)-1]='\0';
    access_requests[access_request_count].type = (type=='W') ? 'W':'R';
    access_request_count++;
    pthread_mutex_unlock(&access_requests_mutex);
    save_access_requests();
    return 1;
}

static int find_access_request_index(const char *filename, const char *username, char type) {
    for (int i=0;i<access_request_count;i++) {
        if (strcmp(access_requests[i].filename, filename)==0 &&
            strcmp(access_requests[i].username, username)==0 &&
            access_requests[i].type == type) return i;
    }
    return -1;
}

static int remove_access_request_at(int idx) {
    pthread_mutex_lock(&access_requests_mutex);
    if (idx < 0 || idx >= access_request_count) { pthread_mutex_unlock(&access_requests_mutex); return 0; }
    for (int i=idx;i<access_request_count-1;i++) access_requests[i]=access_requests[i+1];
    access_request_count--;
    pthread_mutex_unlock(&access_requests_mutex);
    save_access_requests();
    return 1;
}

// --- Storage Server List (In-Memory Cache) ---
typedef struct {
    char ip[INET_ADDRSTRLEN];
    int port;
    int file_count; // Track number of files for load balancing
    int is_active; // Track if SS is currently running (1 = active, 0 = inactive)
} StorageServer;

StorageServer ss_list[MAX_STORAGE_SERVERS];
int num_storage_servers = 0;

// --- Active user sessions (prevent duplicate logins) ---
#define MAX_ACTIVE_SESSIONS 1000
typedef struct {
    char username[100];
    int socket_fd;
    time_t login_time;
} ActiveSession;

ActiveSession active_sessions[MAX_ACTIVE_SESSIONS];
int active_session_count = 0;
pthread_mutex_t active_sessions_mutex = PTHREAD_MUTEX_INITIALIZER;

// Check if user is already logged in
int is_user_logged_in(const char* username) {
    pthread_mutex_lock(&active_sessions_mutex);
    for (int i = 0; i < active_session_count; i++) {
        if (strcmp(active_sessions[i].username, username) == 0) {
            pthread_mutex_unlock(&active_sessions_mutex);
            return 1;
        }
    }
    pthread_mutex_unlock(&active_sessions_mutex);
    return 0;
}

// Add user to active sessions
int add_active_session(const char* username, int sock_fd) {
    pthread_mutex_lock(&active_sessions_mutex);
    if (active_session_count >= MAX_ACTIVE_SESSIONS) {
        pthread_mutex_unlock(&active_sessions_mutex);
        return 0;
    }
    strncpy(active_sessions[active_session_count].username, username, 99);
    active_sessions[active_session_count].username[99] = '\0';
    active_sessions[active_session_count].socket_fd = sock_fd;
    active_sessions[active_session_count].login_time = time(NULL);
    active_session_count++;
    pthread_mutex_unlock(&active_sessions_mutex);
    return 1;
}

// Remove user from active sessions
void remove_active_session(int sock_fd) {
    pthread_mutex_lock(&active_sessions_mutex);
    for (int i = 0; i < active_session_count; i++) {
        if (active_sessions[i].socket_fd == sock_fd) {
            // Shift remaining sessions
            for (int j = i; j < active_session_count - 1; j++) {
                active_sessions[j] = active_sessions[j + 1];
            }
            active_session_count--;
            break;
        }
    }
    pthread_mutex_unlock(&active_sessions_mutex);
}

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

// --- Virtual Folder System (User-Specific) ---
// Maps: user -> folder_path -> list of filenames
typedef struct {
    char username[100];
    char folder_path[512];  // e.g., "projects" or "projects/work"
    long created_time;
} VirtualFolder;

typedef struct {
    char filename[256];     // The actual file name (e.g., "report.txt")
    char folder_path[512];  // Virtual folder location (e.g., "projects/work")
    char owner[100];        // File owner
} FileLocation;

#define MAX_VIRTUAL_FOLDERS 1000
#define MAX_FILE_LOCATIONS 1000

VirtualFolder virtual_folders[MAX_VIRTUAL_FOLDERS];
int num_virtual_folders = 0;

FileLocation file_locations[MAX_FILE_LOCATIONS];
int num_file_locations = 0;

pthread_mutex_t virtual_folders_mutex = PTHREAD_MUTEX_INITIALIZER;

// ==================== Efficient Search with Caching ====================

// Hash table for O(1) file lookup
#define HASH_TABLE_SIZE 1024
#define MAX_FILES_PER_BUCKET 100

typedef struct FileHashNode {
    char filename[256];
    int ss_port1;
    int ss_port2;
    char owner[100];
    struct FileHashNode* next;
} FileHashNode;

FileHashNode* file_hash_table[HASH_TABLE_SIZE];
pthread_mutex_t hash_table_mutex = PTHREAD_MUTEX_INITIALIZER;

// LRU Cache for recent searches
#define CACHE_SIZE 256

typedef struct CacheNode {
    char filename[256];
    char ss_ip[INET_ADDRSTRLEN];
    int ss_port;
    long timestamp;
    struct CacheNode* prev;
    struct CacheNode* next;
} CacheNode;

CacheNode* cache_head = NULL;
CacheNode* cache_tail = NULL;
CacheNode* cache_map[CACHE_SIZE]; // Array of pointers for quick lookup
int cache_count = 0;
pthread_mutex_t cache_mutex = PTHREAD_MUTEX_INITIALIZER;

// Simple hash function
unsigned int hash_string(const char* str) {
    unsigned int hash = 5381;
    int c;
    while ((c = *str++)) {
        hash = ((hash << 5) + hash) + c; // hash * 33 + c
    }
    return hash % HASH_TABLE_SIZE;
}

// Initialize hash table
void init_hash_table() {
    pthread_mutex_lock(&hash_table_mutex);
    for (int i = 0; i < HASH_TABLE_SIZE; i++) {
        file_hash_table[i] = NULL;
    }
    pthread_mutex_unlock(&hash_table_mutex);
    log_message("INFO", "File hash table initialized");
}

// Add file to hash table
void hash_table_add(const char* filename, int ss_port1, int ss_port2, const char* owner) {
    pthread_mutex_lock(&hash_table_mutex);
    
    unsigned int hash = hash_string(filename);
    
    // Check if already exists
    FileHashNode* current = file_hash_table[hash];
    while (current) {
        if (strcmp(current->filename, filename) == 0) {
            // Update existing entry
            current->ss_port1 = ss_port1;
            current->ss_port2 = ss_port2;
            strncpy(current->owner, owner, sizeof(current->owner) - 1);
            current->owner[sizeof(current->owner) - 1] = '\0';
            pthread_mutex_unlock(&hash_table_mutex);
            return;
        }
        current = current->next;
    }
    
    // Add new node at beginning of chain
    FileHashNode* new_node = (FileHashNode*)malloc(sizeof(FileHashNode));
    if (new_node) {
        strncpy(new_node->filename, filename, sizeof(new_node->filename) - 1);
        new_node->filename[sizeof(new_node->filename) - 1] = '\0';
        strncpy(new_node->owner, owner, sizeof(new_node->owner) - 1);
        new_node->owner[sizeof(new_node->owner) - 1] = '\0';
        new_node->ss_port1 = ss_port1;
        new_node->ss_port2 = ss_port2;
        new_node->next = file_hash_table[hash];
        file_hash_table[hash] = new_node;
    }
    
    pthread_mutex_unlock(&hash_table_mutex);
}

// Search file in hash table (O(1) average case)
int hash_table_find(const char* filename, int* ss_port1, int* ss_port2) {
    pthread_mutex_lock(&hash_table_mutex);
    
    unsigned int hash = hash_string(filename);
    FileHashNode* current = file_hash_table[hash];
    
    while (current) {
        if (strcmp(current->filename, filename) == 0) {
            *ss_port1 = current->ss_port1;
            *ss_port2 = current->ss_port2;
            pthread_mutex_unlock(&hash_table_mutex);
            return 1;
        }
        current = current->next;
    }
    
    pthread_mutex_unlock(&hash_table_mutex);
    return 0;
}

// Remove file from hash table
void hash_table_remove(const char* filename) {
    pthread_mutex_lock(&hash_table_mutex);
    
    unsigned int hash = hash_string(filename);
    FileHashNode* current = file_hash_table[hash];
    FileHashNode* prev = NULL;
    
    while (current) {
        if (strcmp(current->filename, filename) == 0) {
            if (prev) {
                prev->next = current->next;
            } else {
                file_hash_table[hash] = current->next;
            }
            free(current);
            pthread_mutex_unlock(&hash_table_mutex);
            return;
        }
        prev = current;
        current = current->next;
    }
    
    pthread_mutex_unlock(&hash_table_mutex);
}

// Load all files into hash table from files.dat
void load_hash_table_from_disk() {
    pthread_mutex_lock(&file_list_mutex);
    
    FILE* file = fopen("files.dat", "r");
    if (!file) {
        pthread_mutex_unlock(&file_list_mutex);
        log_message("INFO", "No files.dat found, hash table empty");
        return;
    }
    
    char line[MAX_BUFFER];
    int count = 0;
    
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) == 0) continue;
        
        char filename[256], owner[100];
        int ss_port1, ss_port2;
        
        // Parse: filename,ss_port1,ss_port2,owner,...
        if (sscanf(line, "%255[^,],%d,%d,%99[^,]", filename, &ss_port1, &ss_port2, owner) >= 4) {
            hash_table_add(filename, ss_port1, ss_port2, owner);
            count++;
        }
    }
    
    fclose(file);
    pthread_mutex_unlock(&file_list_mutex);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Loaded %d files into hash table", count);
    log_message("INFO", log_buf);
}

// LRU Cache functions
void cache_move_to_front(CacheNode* node) {
    if (node == cache_head) return;
    
    // Remove from current position
    if (node->prev) node->prev->next = node->next;
    if (node->next) node->next->prev = node->prev;
    if (node == cache_tail) cache_tail = node->prev;
    
    // Move to front
    node->prev = NULL;
    node->next = cache_head;
    if (cache_head) cache_head->prev = node;
    cache_head = node;
    if (!cache_tail) cache_tail = node;
}

void cache_add(const char* filename, const char* ss_ip, int ss_port) {
    pthread_mutex_lock(&cache_mutex);
    
    // Check if already in cache
    for (int i = 0; i < cache_count; i++) {
        if (cache_map[i] && strcmp(cache_map[i]->filename, filename) == 0) {
            // Update and move to front
            strncpy(cache_map[i]->ss_ip, ss_ip, sizeof(cache_map[i]->ss_ip) - 1);
            cache_map[i]->ss_ip[sizeof(cache_map[i]->ss_ip) - 1] = '\0';
            cache_map[i]->ss_port = ss_port;
            cache_map[i]->timestamp = time(NULL);
            cache_move_to_front(cache_map[i]);
            pthread_mutex_unlock(&cache_mutex);
            return;
        }
    }
    
    // Create new node
    CacheNode* new_node = (CacheNode*)malloc(sizeof(CacheNode));
    if (!new_node) {
        pthread_mutex_unlock(&cache_mutex);
        return;
    }
    
    strncpy(new_node->filename, filename, sizeof(new_node->filename) - 1);
    new_node->filename[sizeof(new_node->filename) - 1] = '\0';
    strncpy(new_node->ss_ip, ss_ip, sizeof(new_node->ss_ip) - 1);
    new_node->ss_ip[sizeof(new_node->ss_ip) - 1] = '\0';
    new_node->ss_port = ss_port;
    new_node->timestamp = time(NULL);
    new_node->prev = NULL;
    new_node->next = cache_head;
    
    if (cache_head) cache_head->prev = new_node;
    cache_head = new_node;
    if (!cache_tail) cache_tail = new_node;
    
    // Add to map
    if (cache_count < CACHE_SIZE) {
        cache_map[cache_count++] = new_node;
    } else {
        // Evict LRU (tail)
        CacheNode* old_tail = cache_tail;
        cache_tail = cache_tail->prev;
        if (cache_tail) cache_tail->next = NULL;
        
        // Remove from map
        for (int i = 0; i < cache_count; i++) {
            if (cache_map[i] == old_tail) {
                cache_map[i] = new_node;
                break;
            }
        }
        
        free(old_tail);
    }
    
    pthread_mutex_unlock(&cache_mutex);
}

int cache_lookup(const char* filename, char* ss_ip, int* ss_port) {
    pthread_mutex_lock(&cache_mutex);
    
    for (int i = 0; i < cache_count; i++) {
        if (cache_map[i] && strcmp(cache_map[i]->filename, filename) == 0) {
            // Cache hit!
            strncpy(ss_ip, cache_map[i]->ss_ip, INET_ADDRSTRLEN - 1);
            ss_ip[INET_ADDRSTRLEN - 1] = '\0';
            *ss_port = cache_map[i]->ss_port;
            cache_move_to_front(cache_map[i]);
            pthread_mutex_unlock(&cache_mutex);
            
            char log_buf[MAX_BUFFER];
            snprintf(log_buf, sizeof(log_buf), "Cache HIT for file: %s", filename);
            log_message("DEBUG", log_buf);
            return 1;
        }
    }
    
    pthread_mutex_unlock(&cache_mutex);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Cache MISS for file: %s", filename);
    log_message("DEBUG", log_buf);
    return 0;
}

void cache_invalidate(const char* filename) {
    pthread_mutex_lock(&cache_mutex);
    
    for (int i = 0; i < cache_count; i++) {
        if (cache_map[i] && strcmp(cache_map[i]->filename, filename) == 0) {
            CacheNode* node = cache_map[i];
            
            // Remove from linked list
            if (node->prev) node->prev->next = node->next;
            if (node->next) node->next->prev = node->prev;
            if (node == cache_head) cache_head = node->next;
            if (node == cache_tail) cache_tail = node->prev;
            
            // Remove from map
            for (int j = i; j < cache_count - 1; j++) {
                cache_map[j] = cache_map[j + 1];
            }
            cache_count--;
            
            free(node);
            break;
        }
    }
    
    pthread_mutex_unlock(&cache_mutex);
}

// Global variable to control server shutdown
volatile sig_atomic_t server_running = 1;
int server_sock_fd;

// ==================== Virtual Folder Management Functions ====================

// Validate folder path format (no leading/trailing slashes, no ..)
int is_valid_folder_path(const char* path) {
    if (path == NULL || strlen(path) == 0) return 0;
    if (path[0] == '/' || path[strlen(path)-1] == '/') return 0;
    if (strstr(path, "..") != NULL) return 0;
    if (strstr(path, "//") != NULL) return 0;
    return 1;
}

// Check if virtual folder exists for a user
int virtual_folder_exists(const char* username, const char* folder_path) {
    pthread_mutex_lock(&virtual_folders_mutex);
    for (int i = 0; i < num_virtual_folders; i++) {
        if (strcmp(virtual_folders[i].username, username) == 0 &&
            strcmp(virtual_folders[i].folder_path, folder_path) == 0) {
            pthread_mutex_unlock(&virtual_folders_mutex);
            return 1;
        }
    }
    pthread_mutex_unlock(&virtual_folders_mutex);
    return 0;
}

// Create virtual folder for user
int create_virtual_folder(const char* username, const char* folder_path) {
    pthread_mutex_lock(&virtual_folders_mutex);
    
    // Check if already exists
    for (int i = 0; i < num_virtual_folders; i++) {
        if (strcmp(virtual_folders[i].username, username) == 0 &&
            strcmp(virtual_folders[i].folder_path, folder_path) == 0) {
            pthread_mutex_unlock(&virtual_folders_mutex);
            return 0; // Already exists
        }
    }
    
    if (num_virtual_folders >= MAX_VIRTUAL_FOLDERS) {
        pthread_mutex_unlock(&virtual_folders_mutex);
        return -1;
    }
    
    strncpy(virtual_folders[num_virtual_folders].username, username, 99);
    virtual_folders[num_virtual_folders].username[99] = '\0';
    strncpy(virtual_folders[num_virtual_folders].folder_path, folder_path, 511);
    virtual_folders[num_virtual_folders].folder_path[511] = '\0';
    virtual_folders[num_virtual_folders].created_time = time(NULL);
    num_virtual_folders++;
    
    pthread_mutex_unlock(&virtual_folders_mutex);
    return 1;
}

// Check if parent folder exists (for creating subfolders)
int parent_virtual_folder_exists(const char* username, const char* folder_path) {
    char parent[512];
    strncpy(parent, folder_path, sizeof(parent) - 1);
    parent[sizeof(parent) - 1] = '\0';
    
    char* last_slash = strrchr(parent, '/');
    if (last_slash == NULL) {
        return 1; // Root level, no parent needed
    }
    
    *last_slash = '\0';
    return virtual_folder_exists(username, parent);
}

// Forward declaration
void save_file_locations();

// Set file location (which virtual folder it's in)
void set_file_location(const char* filename, const char* folder_path, const char* owner) {
    pthread_mutex_lock(&virtual_folders_mutex);
    
    // Remove existing location for this file
    for (int i = 0; i < num_file_locations; i++) {
        if (strcmp(file_locations[i].filename, filename) == 0 &&
            strcmp(file_locations[i].owner, owner) == 0) {
            // Found existing - update it
            strncpy(file_locations[i].folder_path, folder_path, 511);
            file_locations[i].folder_path[511] = '\0';
            pthread_mutex_unlock(&virtual_folders_mutex);
            save_file_locations(); // Persist changes
            return;
        }
    }
    
    // Add new location
    if (num_file_locations < MAX_FILE_LOCATIONS) {
        strncpy(file_locations[num_file_locations].filename, filename, 255);
        file_locations[num_file_locations].filename[255] = '\0';
        strncpy(file_locations[num_file_locations].folder_path, folder_path, 511);
        file_locations[num_file_locations].folder_path[511] = '\0';
        strncpy(file_locations[num_file_locations].owner, owner, 99);
        file_locations[num_file_locations].owner[99] = '\0';
        num_file_locations++;
    }
    
    pthread_mutex_unlock(&virtual_folders_mutex);
    save_file_locations(); // Persist changes
}

// Get file location (which folder it's in, if any)
int get_file_location(const char* filename, const char* owner, char* folder_path) {
    pthread_mutex_lock(&virtual_folders_mutex);
    
    for (int i = 0; i < num_file_locations; i++) {
        if (strcmp(file_locations[i].filename, filename) == 0 &&
            strcmp(file_locations[i].owner, owner) == 0) {
            strcpy(folder_path, file_locations[i].folder_path);
            pthread_mutex_unlock(&virtual_folders_mutex);
            return 1;
        }
    }
    
    pthread_mutex_unlock(&virtual_folders_mutex);
    return 0;
}

// Remove file location (when file is deleted)
void remove_file_location(const char* filename, const char* owner) {
    pthread_mutex_lock(&virtual_folders_mutex);
    
    for (int i = 0; i < num_file_locations; i++) {
        if (strcmp(file_locations[i].filename, filename) == 0 &&
            strcmp(file_locations[i].owner, owner) == 0) {
            // Shift remaining entries down
            for (int j = i; j < num_file_locations - 1; j++) {
                file_locations[j] = file_locations[j + 1];
            }
            num_file_locations--;
            pthread_mutex_unlock(&virtual_folders_mutex);
            save_file_locations(); // Persist changes
            return;
        }
    }
    
    pthread_mutex_unlock(&virtual_folders_mutex);
}

// Save file locations to disk (folders.dat)
void save_file_locations() {
    pthread_mutex_lock(&virtual_folders_mutex);
    FILE *f = fopen("folders.dat", "w");
    if (!f) { 
        pthread_mutex_unlock(&virtual_folders_mutex); 
        log_message("ERROR", "Could not save folders.dat");
        return; 
    }
    for (int i = 0; i < num_file_locations; i++) {
        fprintf(f, "%s,%s,%s\n", 
                file_locations[i].filename, 
                file_locations[i].owner,
                file_locations[i].folder_path);
    }
    fclose(f);
    pthread_mutex_unlock(&virtual_folders_mutex);
}

// Load file locations from disk (folders.dat)
void load_file_locations() {
    pthread_mutex_lock(&virtual_folders_mutex);
    num_file_locations = 0;
    FILE *f = fopen("folders.dat", "r");
    if (!f) { 
        pthread_mutex_unlock(&virtual_folders_mutex); 
        log_message("INFO", "No folders.dat found, starting with empty folder structure");
        return; 
    }
    char line[MAX_BUFFER];
    while (fgets(line, sizeof(line), f) && num_file_locations < MAX_FILE_LOCATIONS) {
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) == 0) continue;
        
        char filename[256], owner[100], folder_path[512];
        if (sscanf(line, "%255[^,],%99[^,],%511[^\n]", filename, owner, folder_path) == 3) {
            strncpy(file_locations[num_file_locations].filename, filename, 255);
            file_locations[num_file_locations].filename[255] = '\0';
            strncpy(file_locations[num_file_locations].owner, owner, 99);
            file_locations[num_file_locations].owner[99] = '\0';
            strncpy(file_locations[num_file_locations].folder_path, folder_path, 511);
            file_locations[num_file_locations].folder_path[511] = '\0';
            num_file_locations++;
        }
    }
    fclose(f);
    pthread_mutex_unlock(&virtual_folders_mutex);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Loaded %d file locations from folders.dat", num_file_locations);
    log_message("INFO", log_buf);
}

// --- Persistence Functions ---

// Gets the next available SS port using round-robin.
// Returns -1 if no storage servers are registered.
// Check if a storage server is alive by attempting a quick connection
int is_storage_server_alive(const char* ip, int port) {
    int test_sock = socket(AF_INET, SOCK_STREAM, 0);
    if (test_sock < 0) return 0;
    
    // Set short timeout for connection attempt
    struct timeval timeout;
    timeout.tv_sec = 0;
    timeout.tv_usec = 100000; // 100ms
    setsockopt(test_sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(test_sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    
    struct sockaddr_in ss_addr;
    memset(&ss_addr, 0, sizeof(ss_addr));
    ss_addr.sin_family = AF_INET;
    ss_addr.sin_port = htons(port);
    inet_pton(AF_INET, ip, &ss_addr.sin_addr);
    
    int result = connect(test_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr));
    close(test_sock);
    
    return (result == 0) ? 1 : 0;
}

int get_available_storage_server() {
    int selected_port = -1;

    pthread_mutex_lock(&ss_list_mutex);

    if (num_storage_servers == 0) {
        // No servers available
        log_message("WARN", "CREATE request failed: No Storage Servers registered.");
    } else {
        // First, update active status for all storage servers
        for (int i = 0; i < num_storage_servers; i++) {
            ss_list[i].is_active = is_storage_server_alive(ss_list[i].ip, ss_list[i].port);
        }
        
        // Load balancing: Select ACTIVE SS with minimum file count
        int min_file_count = -1;
        int min_index = -1;
        
        for (int i = 0; i < num_storage_servers; i++) {
            if (ss_list[i].is_active) {
                if (min_index == -1 || ss_list[i].file_count < min_file_count) {
                    min_file_count = ss_list[i].file_count;
                    min_index = i;
                }
            }
        }
        
        if (min_index != -1) {
            selected_port = ss_list[min_index].port;
            // Increment file count for the selected SS
            ss_list[min_index].file_count++;
            
            char log_buf[MAX_BUFFER];
            snprintf(log_buf, sizeof(log_buf), 
                    "Load balancing: Selected SS at port %d with %d files (now %d)", 
                    selected_port, min_file_count, ss_list[min_index].file_count);
            log_message("INFO", log_buf);
        } else {
            log_message("WARN", "CREATE request failed: No active Storage Servers available.");
        }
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
    
    // Add to hash table for O(1) lookup
    hash_table_add(filename, ss_port1, ss_port2, owner);
    
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Added file %s to hash table (ports: %d, %d)", filename, ss_port1, ss_port2);
    log_message("DEBUG", log_buf);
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
        int port, owner_val;
        
        // Format: filename,port,owner,... (owner can be numeric)
        // Try parsing with owner as string first
        if (sscanf(line, "%255[^,],%d,%99[^,]", stored_filename, &port, stored_owner) >= 3) {
            if (strcmp(stored_filename, filename) == 0) {
                strncpy(owner, stored_owner, 99);
                owner[99] = '\0';
                fclose(file);
                pthread_mutex_unlock(&file_list_mutex);
                return 1;
            }
        }
        // Fallback: try parsing owner as integer (for purely numeric usernames)
        else if (sscanf(line, "%255[^,],%d,%d", stored_filename, &port, &owner_val) >= 3) {
            if (strcmp(stored_filename, filename) == 0) {
                snprintf(owner, 100, "%d", owner_val);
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
    // Step 1: Check cache first (O(1) lookup)
    if (cache_lookup(filename, ss_ip, ss_port)) {
        // Cache hit - we're done!
        return 1;
    }
    
    // Step 2: Cache miss - check hash table (O(1) average case)
    int ss_port1, ss_port2;
    if (hash_table_find(filename, &ss_port1, &ss_port2)) {
        *ss_port = ss_port1; // Use primary storage server
        
        // Find IP for this port
        pthread_mutex_lock(&ss_list_mutex);
        int found = 0;
        for (int i = 0; i < num_storage_servers; i++) {
            if (ss_list[i].port == *ss_port) {
                strcpy(ss_ip, ss_list[i].ip);
                found = 1;
                break;
            }
        }
        pthread_mutex_unlock(&ss_list_mutex);
        
        if (found) {
            // Add to cache for future lookups
            cache_add(filename, ss_ip, *ss_port);
            
            char log_buf[MAX_BUFFER];
            snprintf(log_buf, sizeof(log_buf), "Hash table HIT for %s, added to cache", filename);
            log_message("DEBUG", log_buf);
            return 1;
        }
    }
    
    // Step 3: Not in hash table - fallback to disk scan (O(n) - slowest path)
    char log_buf[MAX_BUFFER];
    snprintf(log_buf, sizeof(log_buf), "Hash table MISS for %s, scanning disk", filename);
    log_message("DEBUG", log_buf);
    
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
            
            if (found) {
                // Found via disk scan - add to cache AND hash table for future
                cache_add(filename, ss_ip, *ss_port);
                
                // Extract owner from line for hash table
                char owner[100] = "unknown";
                strtok(NULL, ","); // Skip ss_port2
                char* owner_str = strtok(NULL, ",");
                if (owner_str) {
                    strncpy(owner, owner_str, sizeof(owner) - 1);
                    owner[sizeof(owner) - 1] = '\0';
                }
                
                hash_table_add(fname, *ss_port, -1, owner);
            }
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
                
                // Check if user is already logged in from another client
                if (is_user_logged_in(username)) {
                    send(client_sock_fd, "ERROR: User already logged in from another client\n", 50, 0);
                    sprintf(log_buf, "Duplicate login attempt rejected for user '%s'", username);
                    log_message("WARN", log_buf);
                    close(client_sock_fd);
                    return NULL;
                }
                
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
                
                // Add to active sessions
                add_active_session(username, client_sock_fd);
                
                // Send "OK" acknowledgment back to client
                send(client_sock_fd, "REG_OK\n", 7, 0);

            } else if (strncmp(buffer, "REGISTER_SS ", 12) == 0) {
                // Format: REGISTER_SS <port> [file1,file2,...]
                char* rest = buffer + 12;
                char* space_pos = strchr(rest, ' ');
                
                int ss_port = atoi(rest);
                int initial_file_count = 0;
                
                // Count files in the file list if provided
                if (space_pos != NULL) {
                    char* file_list = space_pos + 1;
                    // Count commas to get file count
                    for (char* p = file_list; *p; p++) {
                        if (*p == ',') initial_file_count++;
                    }
                    // If there's at least one character, there's at least one file
                    if (strlen(file_list) > 0 && file_list[0] != '\n') {
                        initial_file_count++;
                    }
                }
                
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
                        ss_list[num_storage_servers].file_count = initial_file_count;
                        ss_list[num_storage_servers].is_active = 1; // Mark as active on registration
                        num_storage_servers++;
                        
                        sprintf(log_buf, "Storage Server registered from %s:%d with %d files (Total SS: %d)", 
                                peer_ip, ss_port, initial_file_count, num_storage_servers);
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

            } else if (strncmp(buffer, "VIEW", 4) == 0 && (buffer[4] == ' ' || buffer[4] == '\n' || buffer[4] == '\0')) {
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
                        
                        // Get file location (folder path)
                        char folder_path[512] = "";
                        char full_path[768];
                        get_file_location(filename, owner, folder_path);
                        
                        // Build full path: folder/filename or just filename if in root
                        if (strlen(folder_path) > 0) {
                            snprintf(full_path, sizeof(full_path), "%s/%s", folder_path, filename);
                        } else {
                            strncpy(full_path, filename, sizeof(full_path) - 1);
                            full_path[sizeof(full_path) - 1] = '\0';
                        }
                        
                        if (show_details) {
                            // Format time
                            char time_str[20];
                            struct tm* tm_info = localtime(&last_access);
                            strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", tm_info);
                            
                            char detail_line[MAX_BUFFER];
                            snprintf(detail_line, sizeof(detail_line), 
                                    "| %-12s | %7ld | %7ld | %-18s | %-13s |\n",
                                    full_path, word_count, char_count, time_str, owner);
                            strcat(response, detail_line);
                        } else {
                            // Simple format: ---> folder/filename (or just filename if in root)
                            strcat(response, "---> ");
                            strcat(response, full_path);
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
                        send_error(client_sock_fd, ERR_FILE_ALREADY_EXISTS, filename);
                        
                        sprintf(log_buf, "User '%s' tried to create duplicate file '%s'", 
                                registered_username, filename);
                        log_message("WARN", log_buf);
                    } else {
                        // Get SS for this file using round-robin (single server only)
                        int ss_port1 = get_available_storage_server();
                    
                        // Check if we have at least one SS
                        if (ss_port1 == -1) {
                            send_error(client_sock_fd, ERR_SS_NOT_AVAILABLE, "No storage servers registered");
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
                            
                            // Initialize file location in root (empty folder path)
                            set_file_location(filename, "", registered_username);
                        
                            // Forward CREATE to Storage Server
                            if (ss_ip1) {
                                int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
                                int success = 0;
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
                                        
                                        sprintf(log_buf, "Forwarding to SS: %s", create_cmd);
                                        log_message("DEBUG", log_buf);
                                        
                                        send(ss_sock, create_cmd, strlen(create_cmd), 0);
                                        
                                        char ack[100];
                                        ssize_t ack_bytes = read(ss_sock, ack, sizeof(ack) - 1);
                                        if (ack_bytes > 0) {
                                            ack[ack_bytes] = '\0';
                                            sprintf(log_buf, "SS responded: %s", ack);
                                            log_message("DEBUG", log_buf);
                                            success = 1;
                                        } else {
                                            log_message("WARN", "No response from SS for CREATE");
                                        }
                                    } else {
                                        sprintf(log_buf, "Failed to connect to SS at %s:%d", ss_ip1, ss_port1);
                                        log_message("WARN", log_buf);
                                    }
                                    close(ss_sock);
                                } else {
                                    log_message("WARN", "Failed to create socket for SS connection");
                                }
                                
                                if (success) {
                                    sprintf(log_buf, "User '%s' created file '%s' (assigned to SS %d)", 
                                        registered_username, filename, ss_port1);
                                    log_message("INFO", log_buf);
                                    
                                    char response[100];
                                    sprintf(response, "File '%s' created successfully.\n", filename);
                                    send(client_sock_fd, response, strlen(response), 0);
                                } else {
                                    send_error(client_sock_fd, ERR_CONNECTION_FAILED, 
                                              "Failed to connect to storage server");
                                }
                            } else {
                                send_error(client_sock_fd, ERR_SS_NOT_AVAILABLE, 
                                          "Storage server not available");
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
                    send_error(client_sock_fd, ERR_PERMISSION_DENIED, "Read access denied for this file");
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
                    send_error(client_sock_fd, ERR_FILE_NOT_FOUND, filename);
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
                    send_error(client_sock_fd, ERR_PERMISSION_DENIED, "Write access denied for this file");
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
                
                // Validate flag format
                if (strcmp(flag, "-R") != 0 && strcmp(flag, "-W") != 0) {
                    send(client_sock_fd, "ERROR: Invalid flag. Use -R for read access or -W for write access.\n", 69, 0);
                    continue;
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
                    const char* display_mode = "R";
                    if (strcmp(flag, "-W") == 0) {
                        mode = "RW";
                        display_mode = "W";
                    }
                    
                    if (add_acl_entry(filename, target_user, mode)) {
                        char response[MAX_BUFFER];
                        snprintf(response, sizeof(response), 
                                "Access granted: '%s' now has %s access to '%s'.\n", 
                                target_user, display_mode, filename);
                        send(client_sock_fd, response, strlen(response), 0);
                        
                        sprintf(log_buf, "User '%s' granted %s access to '%s' for '%s'", 
                                registered_username, display_mode, filename, target_user);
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
                    // Check for resource contention before deleting
                    char ss_ip[INET_ADDRSTRLEN];
                    int ss_port;
                    int has_contention = 0;
                    
                    if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                        int check_sock = socket(AF_INET, SOCK_STREAM, 0);
                        if (check_sock >= 0) {
                            struct sockaddr_in check_addr;
                            memset(&check_addr, 0, sizeof(check_addr));
                            check_addr.sin_family = AF_INET;
                            check_addr.sin_port = htons(ss_port);
                            inet_pton(AF_INET, ss_ip, &check_addr.sin_addr);
                            
                            if (connect(check_sock, (struct sockaddr*)&check_addr, sizeof(check_addr)) == 0) {
                                char check_cmd[MAX_BUFFER];
                                snprintf(check_cmd, sizeof(check_cmd), "CHECK_LOCK %s\n", filename);
                                send(check_sock, check_cmd, strlen(check_cmd), 0);
                                
                                char lock_response[100];
                                ssize_t n = recv(check_sock, lock_response, sizeof(lock_response) - 1, 0);
                                if (n > 0) {
                                    lock_response[n] = '\0';
                                    if (strncmp(lock_response, "LOCKED", 6) == 0) {
                                        has_contention = 1;
                                        send_error(client_sock_fd, ERR_RESOURCE_LOCKED,
                                                  "Cannot delete - file is currently being modified");
                                        sprintf(log_buf, "User '%s' DELETE blocked - file '%s' has active writes",
                                               registered_username, filename);
                                        log_message("WARN", log_buf);
                                    }
                                }
                            }
                            close(check_sock);
                        }
                    }
                    
                    if (has_contention) {
                        continue;
                    }
                    
                    // Find SS and send delete request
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
                                        // Decrement file count for this SS
                                        pthread_mutex_lock(&ss_list_mutex);
                                        for (int i = 0; i < num_storage_servers; i++) {
                                            if (ss_list[i].port == ss_port) {
                                                if (ss_list[i].file_count > 0) {
                                                    ss_list[i].file_count--;
                                                }
                                                break;
                                            }
                                        }
                                        pthread_mutex_unlock(&ss_list_mutex);
                                        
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
                                        
                                        // Invalidate cache and remove from hash table
                                        cache_invalidate(filename);
                                        hash_table_remove(filename);
                                        
                                        // Remove from virtual folder metadata
                                        remove_file_location(filename, registered_username);
                                        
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
                
                // For UNDO: Check for resource contention before proceeding
                if (strcmp(command, "UNDO") == 0) {
                    char ss_ip_check[INET_ADDRSTRLEN];
                    int ss_port_check;
                    if (find_file_storage_server(filename, ss_ip_check, &ss_port_check)) {
                        int ss_sock = socket(AF_INET, SOCK_STREAM, 0);
                        if (ss_sock >= 0) {
                            struct sockaddr_in ss_addr;
                            memset(&ss_addr, 0, sizeof(ss_addr));
                            ss_addr.sin_family = AF_INET;
                            ss_addr.sin_port = htons(ss_port_check);
                            inet_pton(AF_INET, ss_ip_check, &ss_addr.sin_addr);
                            
                            if (connect(ss_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) == 0) {
                                char check_cmd[MAX_BUFFER];
                                snprintf(check_cmd, sizeof(check_cmd), "CHECK_LOCK %s\n", filename);
                                send(ss_sock, check_cmd, strlen(check_cmd), 0);
                                
                                char lock_response[100];
                                ssize_t n = recv(ss_sock, lock_response, sizeof(lock_response) - 1, 0);
                                if (n > 0) {
                                    lock_response[n] = '\0';
                                    if (strncmp(lock_response, "LOCKED", 6) == 0) {
                                        close(ss_sock);
                                        send_error(client_sock_fd, ERR_RESOURCE_LOCKED, 
                                                  "File is currently being modified by another user");
                                        sprintf(log_buf, "User '%s' UNDO blocked - file '%s' has active write operations",
                                               registered_username, filename);
                                        log_message("WARN", log_buf);
                                        continue;
                                    }
                                }
                            }
                            close(ss_sock);
                        }
                    }
                }
                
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
                                // Set socket timeout to prevent hanging (1 second)
                                struct timeval timeout;
                                timeout.tv_sec = 1;
                                timeout.tv_usec = 0;
                                setsockopt(ss_sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
                                
                                char read_cmd[MAX_BUFFER];
                                snprintf(read_cmd, sizeof(read_cmd), "READ %s\n", filename);
                                send(ss_sock, read_cmd, strlen(read_cmd), 0);
                                
                                char file_content[MAX_BUFFER * 10] = {0};
                                char temp[MAX_BUFFER];
                                ssize_t bytes;
                                int first_read = 1;
                                int eof_found = 0;
                                
                                while (!eof_found && (bytes = read(ss_sock, temp, sizeof(temp) - 1)) > 0) {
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
                                    
                                    // Check for END_OF_FILE marker
                                    if (strstr(temp, "END_OF_FILE")) {
                                        char* end_pos = strstr(temp, "END_OF_FILE");
                                        // Backtrack to remove the newline before END_OF_FILE if present
                                        if (end_pos > temp && *(end_pos - 1) == '\n') {
                                            *(end_pos - 1) = '\0';
                                        } else {
                                            *end_pos = '\0';
                                        }
                                        if (strlen(temp) > 0) {
                                            strcat(file_content, temp);
                                        }
                                        eof_found = 1;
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
                                
                                // Execute commands line-by-line on NM and send output to client
                                if (strlen(file_content) > 0) {
                                    // Split into lines and execute each separately
                                    char* line = strtok(file_content, "\n");
                                    char accumulated_output[MAX_BUFFER * 5] = {0};
                                    size_t total_output_len = 0;
                                    
                                    while (line != NULL) {
                                        // Skip empty lines and trim whitespace
                                        while (*line == ' ' || *line == '\t') line++;
                                        
                                        // Skip any line containing END_OF_FILE or READ_OK markers
                                        if (strlen(line) > 0 && 
                                            strstr(line, "END_OF_FILE") == NULL && 
                                            strstr(line, "READ_OK") == NULL) {
                                            // Build command
                                            char cmd[MAX_BUFFER * 2];
                                            snprintf(cmd, sizeof(cmd), "/bin/sh -c '%s' 2>&1", line);
                                            
                                            FILE* pipe = popen(cmd, "r");
                                            if (pipe) {
                                                char output[MAX_BUFFER];
                                                while (fgets(output, sizeof(output), pipe)) {
                                                    // Accumulate output with bounds check
                                                    size_t output_len = strlen(output);
                                                    if (total_output_len + output_len < sizeof(accumulated_output) - 100) {
                                                        strcat(accumulated_output, output);
                                                        total_output_len += output_len;
                                                    } else {
                                                        // Output too large, truncate
                                                        strcat(accumulated_output, "\n[Output truncated]\n");
                                                        break;
                                                    }
                                                }
                                                pclose(pipe);
                                            }
                                        }
                                        line = strtok(NULL, "\n");
                                    }
                                    
                                    // Send all accumulated output at once
                                    if (total_output_len > 0) {
                                        send(client_sock_fd, accumulated_output, strlen(accumulated_output), 0);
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
                
            } else if (strncmp(buffer, "CREATEFOLDER ", 13) == 0) {
                // CREATEFOLDER <foldername> - Virtual folder (no physical creation)
                char folder_path[512];
                sscanf(buffer + 13, "%511s", folder_path);
                
                // Validate folder path
                if (!is_valid_folder_path(folder_path)) {
                    send(client_sock_fd, "ERROR: Invalid folder path. No leading/trailing slashes or '..' allowed.\n", 75, 0);
                } else if (virtual_folder_exists(registered_username, folder_path)) {
                    char error_msg[MAX_BUFFER];
                    snprintf(error_msg, sizeof(error_msg), "ERROR: Folder '%s' already exists.\n", folder_path);
                    send(client_sock_fd, error_msg, strlen(error_msg), 0);
                } else if (!parent_virtual_folder_exists(registered_username, folder_path)) {
                    send(client_sock_fd, "ERROR: Parent folder does not exist. Create parent folders first.\n", 68, 0);
                } else {
                    // Create virtual folder (metadata only)
                    int result = create_virtual_folder(registered_username, folder_path);
                    if (result > 0) {
                        char success_msg[MAX_BUFFER];
                        snprintf(success_msg, sizeof(success_msg), 
                                "Folder '%s' created successfully.\n", folder_path);
                        send(client_sock_fd, success_msg, strlen(success_msg), 0);
                        
                        char lb[MAX_BUFFER];
                        snprintf(lb, sizeof(lb), "User '%s' created virtual folder '%s'", 
                                registered_username, folder_path);
                        log_message("INFO", lb);
                    } else if (result == 0) {
                        send(client_sock_fd, "ERROR: Folder already exists.\n", 31, 0);
                    } else {
                        send(client_sock_fd, "ERROR: Maximum folders limit reached.\n", 40, 0);
                    }
                }
                
            } else if (strncmp(buffer, "VIEWFOLDER ", 11) == 0) {
                // VIEWFOLDER <foldername> - Show virtual folder contents
                char folder_path[512];
                sscanf(buffer + 11, "%511s", folder_path);
                
                // Allow viewing root with "/" or empty
                int viewing_root = (strcmp(folder_path, "/") == 0 || strlen(folder_path) == 0);
                
                if (!viewing_root && !virtual_folder_exists(registered_username, folder_path)) {
                    char error_msg[MAX_BUFFER];
                    snprintf(error_msg, sizeof(error_msg), "ERROR: Folder '%s' does not exist.\n", folder_path);
                    send(client_sock_fd, error_msg, strlen(error_msg), 0);
                } else {
                    // Build response showing folder contents
                    char response[MAX_BUFFER * 4] = "";
                    int found_items = 0;
                    
                    // Show subfolders
                    pthread_mutex_lock(&virtual_folders_mutex);
                    for (int i = 0; i < num_virtual_folders; i++) {
                        if (strcmp(virtual_folders[i].username, registered_username) != 0) continue;
                        
                        if (viewing_root) {
                            // Show root-level folders (no slash in path)
                            if (strchr(virtual_folders[i].folder_path, '/') == NULL) {
                                char line[MAX_BUFFER];
                                snprintf(line, sizeof(line), "[DIR]  %s\n", virtual_folders[i].folder_path);
                                strcat(response, line);
                                found_items = 1;
                            }
                        } else {
                            // Show direct subfolders (folder_path/something but not folder_path/a/b)
                            int folder_len = strlen(folder_path);
                            if (strncmp(virtual_folders[i].folder_path, folder_path, folder_len) == 0 &&
                                virtual_folders[i].folder_path[folder_len] == '/') {
                                // This is a subfolder
                                const char* subfolder_part = virtual_folders[i].folder_path + folder_len + 1;
                                // Check if it's direct (no more slashes)
                                if (strchr(subfolder_part, '/') == NULL) {
                                    char line[MAX_BUFFER];
                                    snprintf(line, sizeof(line), "[DIR]  %s\n", subfolder_part);
                                    strcat(response, line);
                                    found_items = 1;
                                }
                            }
                        }
                    }
                    
                    // Show files in this folder
                    for (int i = 0; i < num_file_locations; i++) {
                        if (strcmp(file_locations[i].owner, registered_username) != 0) continue;
                        
                        if (viewing_root) {
                            // Show files in root (empty folder_path)
                            if (strlen(file_locations[i].folder_path) == 0) {
                                char line[MAX_BUFFER];
                                snprintf(line, sizeof(line), "[FILE] %s\n", file_locations[i].filename);
                                strcat(response, line);
                                found_items = 1;
                            }
                        } else {
                            // Show files in this specific folder
                            if (strcmp(file_locations[i].folder_path, folder_path) == 0) {
                                char line[MAX_BUFFER];
                                snprintf(line, sizeof(line), "[FILE] %s\n", file_locations[i].filename);
                                strcat(response, line);
                                found_items = 1;
                            }
                        }
                    }
                    pthread_mutex_unlock(&virtual_folders_mutex);
                    
                    if (found_items) {
                        send(client_sock_fd, response, strlen(response), 0);
                    } else {
                        send(client_sock_fd, "Folder is empty.\n", 18, 0);
                    }
                }
                
            } else if (strncmp(buffer, "VIEWFOLDERS", 11) == 0 && (buffer[11] == ' ' || buffer[11] == '\n' || buffer[11] == '\0')) {
                // VIEWFOLDERS [-a] [-l] - List all folders with optional flags
                char* flags = buffer + 11;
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
                
                pthread_mutex_lock(&virtual_folders_mutex);
                
                int has_folders = 0;
                
                // If showing details, print header
                if (show_details) {
                    strcat(response, "|------------------------|-----------|---------------------|--------------|");
                    strcat(response, "\n|      Folder Path       |  Files    |    Created          |    Owner     |");
                    strcat(response, "\n|------------------------|-----------|---------------------|--------------|");
                }
                
                // Collect all unique folder paths for the user (or all users if -a)
                for (int i = 0; i < num_virtual_folders; i++) {
                    // Access control: check if we should show this folder
                    if (!show_all && strcmp(virtual_folders[i].username, registered_username) != 0) {
                        continue; // Skip folders from other users unless -a flag
                    }
                    
                    has_folders = 1;
                    
                    if (show_details) {
                        // Count files in this folder
                        int file_count = 0;
                        for (int j = 0; j < num_file_locations; j++) {
                            if (strcmp(file_locations[j].folder_path, virtual_folders[i].folder_path) == 0 &&
                                strcmp(file_locations[j].owner, virtual_folders[i].username) == 0) {
                                file_count++;
                            }
                        }
                        
                        // Format timestamp
                        char time_str[20];
                        struct tm* tm_info = localtime(&virtual_folders[i].created_time);
                        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M", tm_info);
                        
                        char detail_line[MAX_BUFFER];
                        snprintf(detail_line, sizeof(detail_line), 
                                "\n| %-22s | %9d | %-19s | %-12s |",
                                virtual_folders[i].folder_path, file_count, time_str, 
                                virtual_folders[i].username);
                        strcat(response, detail_line);
                    } else {
                        // Simple format: ---> folder_path (owner)
                        char line[MAX_BUFFER];
                        if (show_all) {
                            snprintf(line, sizeof(line), "---> %s (owner: %s)\n", 
                                    virtual_folders[i].folder_path, virtual_folders[i].username);
                        } else {
                            snprintf(line, sizeof(line), "---> %s\n", 
                                    virtual_folders[i].folder_path);
                        }
                        strcat(response, line);
                    }
                }
                
                pthread_mutex_unlock(&virtual_folders_mutex);
                
                if (show_details && has_folders) {
                    strcat(response, "\n|------------------------|-----------|---------------------|--------------|");
                }
                
                if (!has_folders) {
                    if (show_all) {
                        strcpy(response, "No folders in system.\n");
                    } else {
                        strcpy(response, "You have no folders.\n");
                    }
                }
                
                send(client_sock_fd, response, strlen(response), 0);
                
                sprintf(log_buf, "User '%s' viewed folders (flags: %s%s)", 
                        registered_username, 
                        show_all ? "-a " : "", 
                        show_details ? "-l" : "");
                log_message("INFO", log_buf);
                
            } else if (strncmp(buffer, "MOVE ", 5) == 0) {
                // MOVE <filename> <foldername> - Move file to virtual folder (metadata only)
                char filename[256], folder_path[512];
                if (sscanf(buffer+5, "%255s %511s", filename, folder_path) != 2) {
                    send(client_sock_fd, "ERROR: Usage: MOVE <filename> <foldername>\n", 44, 0);
                } else {
                    // Validate folder exists
                    if (!virtual_folder_exists(registered_username, folder_path)) {
                        char error_msg[MAX_BUFFER];
                        snprintf(error_msg, sizeof(error_msg), "ERROR: Folder '%s' does not exist.\n", folder_path);
                        send(client_sock_fd, error_msg, strlen(error_msg), 0);
                    } else {
                        // Check if file exists and user has access
                        char ss_ip[INET_ADDRSTRLEN];
                        int ss_port;
                        if (!find_file_storage_server(filename, ss_ip, &ss_port)) {
                            send(client_sock_fd, "ERROR: File not found.\n", 24, 0);
                        } else {
                            // Check ownership or write access
                            char owner[100];
                            if (!get_file_owner(filename, owner)) {
                                send(client_sock_fd, "ERROR: Cannot determine file owner.\n", 37, 0);
                            } else if (strcmp(owner, registered_username) != 0 && 
                                       !has_write_access(filename, registered_username)) {
                                send(client_sock_fd, "ERROR: You don't have permission to move this file.\n", 53, 0);
                            } else {
                                // Update file location (virtual folder assignment)
                                set_file_location(filename, folder_path, owner);
                                
                                char success_msg[MAX_BUFFER];
                                snprintf(success_msg, sizeof(success_msg), 
                                        "File '%s' moved to folder '%s' successfully.\n", 
                                        filename, folder_path);
                                send(client_sock_fd, success_msg, strlen(success_msg), 0);
                                
                                char lb[MAX_BUFFER];
                                snprintf(lb, sizeof(lb), "User '%s' moved '%s' to virtual folder '%s'", 
                                        registered_username, filename, folder_path);
                                log_message("INFO", lb);
                            }
                        }
                    }
                }
                
            } else if (strncmp(buffer, "CHECKPOINT ", 11) == 0 ||
                       strncmp(buffer, "REVERT ", 7) == 0 ||
                       strncmp(buffer, "VIEWCHECKPOINT ", 15) == 0 ||
                       strncmp(buffer, "LISTCHECKPOINTS ", 16) == 0) {
                // Routing for checkpoint features
                char cmd[20];
                char filename[256] = "";
                sscanf(buffer, "%19s %255s", cmd, filename);
                if (strlen(filename) == 0) {
                    send(client_sock_fd, "ERROR: Missing filename\n", 24, 0);
                } else {
                    int allowed = 0;
                    if (strcmp(cmd, "CHECKPOINT") == 0 || strcmp(cmd, "REVERT") == 0) {
                        allowed = has_write_access(filename, registered_username);
                    } else {
                        allowed = has_read_access(filename, registered_username);
                    }
                    if (!allowed) {
                        send(client_sock_fd, "ERROR: Access denied\n", 21, 0);
                    } else {
                        char ss_ip[INET_ADDRSTRLEN];
                        int ss_port;
                        if (find_file_storage_server(filename, ss_ip, &ss_port)) {
                            // Check for resource contention before CHECKPOINT and REVERT
                            if (strcmp(cmd, "CHECKPOINT") == 0 || strcmp(cmd, "REVERT") == 0) {
                                int check_sock = socket(AF_INET, SOCK_STREAM, 0);
                                if (check_sock < 0) {
                                    send_error(client_sock_fd, ERR_CONNECTION_FAILED, "Failed to connect for lock check");
                                } else {
                                    struct sockaddr_in ss_addr;
                                    ss_addr.sin_family = AF_INET;
                                    ss_addr.sin_port = htons(ss_port);
                                    inet_pton(AF_INET, ss_ip, &ss_addr.sin_addr);
                                    
                                    if (connect(check_sock, (struct sockaddr*)&ss_addr, sizeof(ss_addr)) < 0) {
                                        close(check_sock);
                                        send_error(client_sock_fd, ERR_CONNECTION_FAILED, "Failed to connect to storage server");
                                    } else {
                                        char lock_check[512];
                                        snprintf(lock_check, sizeof(lock_check), "CHECK_LOCK %s\n", filename);
                                        send(check_sock, lock_check, strlen(lock_check), 0);
                                        
                                        char lock_resp[32] = {0};
                                        recv(check_sock, lock_resp, sizeof(lock_resp) - 1, 0);
                                        close(check_sock);
                                        
                                        if (strncmp(lock_resp, "LOCKED", 6) == 0) {
                                            if (strcmp(cmd, "CHECKPOINT") == 0) {
                                                send_error(client_sock_fd, ERR_RESOURCE_LOCKED, 
                                                          "Cannot create checkpoint - file is currently being modified by another user");
                                                char lb[MAX_BUFFER];
                                                snprintf(lb, sizeof(lb), "CHECKPOINT rejected for '%s' - resource contention", filename);
                                                log_message("WARNING", lb);
                                            } else {
                                                send_error(client_sock_fd, ERR_RESOURCE_LOCKED, 
                                                          "Cannot revert - file is currently being modified");
                                                char lb[MAX_BUFFER];
                                                snprintf(lb, sizeof(lb), "REVERT rejected for '%s' - resource contention", filename);
                                                log_message("WARNING", lb);
                                            }
                                            return NULL;
                                        }
                                    }
                                }
                            }
                            
                            char out[MAX_BUFFER];
                            if (strcmp(cmd, "CHECKPOINT") == 0)
                                snprintf(out, sizeof(out), "CHECKPOINT_INFO %s %d\n", ss_ip, ss_port);
                            else if (strcmp(cmd, "REVERT") == 0)
                                snprintf(out, sizeof(out), "REVERT_INFO %s %d\n", ss_ip, ss_port);
                            else if (strcmp(cmd, "VIEWCHECKPOINT") == 0)
                                snprintf(out, sizeof(out), "VIEWCHECKPOINT_INFO %s %d\n", ss_ip, ss_port);
                            else
                                snprintf(out, sizeof(out), "LISTCHECKPOINTS_INFO %s %d\n", ss_ip, ss_port);
                            send(client_sock_fd, out, strlen(out), 0);
                            char lb[MAX_BUFFER]; 
                            snprintf(lb, sizeof(lb), "User '%s' requesting %s for '%s' -> SS %s:%d",
                                registered_username, cmd, filename, ss_ip, ss_port);
                            log_message("INFO", lb);
                        } else {
                            send(client_sock_fd, "ERROR: File not found\n", 22, 0);
                        }
                    }
                }
            } else if (strncmp(buffer, "REQUESTACCESS ", 14) == 0) {
                // REQUESTACCESS <filename> <R|W>
                char filename[256]; 
                char type_char='R';
                if (sscanf(buffer+14, "%255s %c", filename, &type_char) < 2) {
                    send(client_sock_fd, "ERROR: Usage REQUESTACCESS <file> <R|W>\n", 41, 0);
                } else {
                    if (type_char!='R' && type_char!='W') { 
                        send(client_sock_fd, "ERROR: Type must be R or W\n", 28, 0); 
                    }
                    else if (!check_file_exists(filename)) { 
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                    }
                    else {
                        char owner[100];
                        if (!get_file_owner(filename, owner)) { 
                            send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                        }
                        else if (strcmp(owner, registered_username)==0) { 
                            send(client_sock_fd, "ERROR: Owner already has full access\n", 38, 0); 
                        }
                        else if ((type_char=='R' && has_read_access(filename, registered_username)) ||
                                 (type_char=='W' && has_write_access(filename, registered_username))) {
                            send(client_sock_fd, "ERROR: You already have requested access\n", 42, 0);
                        } else if (!add_access_request(filename, registered_username, type_char)) {
                            send(client_sock_fd, "ERROR: Duplicate or capacity reached\n", 38, 0);
                        } else {
                            send(client_sock_fd, "REQUESTACCESS_OK\n", 17, 0);
                            char lb[MAX_BUFFER]; 
                            snprintf(lb, sizeof(lb), "User '%s' requested %c access to '%s'", 
                                registered_username, type_char, filename); 
                            log_message("INFO", lb);
                        }
                    }
                }
            } else if (strncmp(buffer, "LISTACCESSREQUESTS ", 19) == 0) {
                // LISTACCESSREQUESTS <filename> (owner only)
                char filename[256];
                if (sscanf(buffer+19, "%255s", filename) != 1) { 
                    send(client_sock_fd, "ERROR: Usage LISTACCESSREQUESTS <file>\n", 40, 0); 
                }
                else if (!check_file_exists(filename)) { 
                    send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                }
                else {
                    char owner[100];
                    if (!get_file_owner(filename, owner)) { 
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                    }
                    else if (strcmp(owner, registered_username)!=0) { 
                        send(client_sock_fd, "ERROR: Only owner can view requests\n", 37, 0); 
                    }
                    else {
                        pthread_mutex_lock(&access_requests_mutex);
                        int any=0; 
                        for (int i=0;i<access_request_count;i++) {
                            if (strcmp(access_requests[i].filename, filename)==0) {
                                char line[MAX_BUFFER]; 
                                snprintf(line, sizeof(line), "---> %s %c\n", 
                                    access_requests[i].username, access_requests[i].type); 
                                send(client_sock_fd, line, strlen(line), 0); 
                                any=1; 
                            }
                        }
                        pthread_mutex_unlock(&access_requests_mutex);
                        if (!any) send(client_sock_fd, "No pending requests.\n", 21, 0);
                    }
                }
            } else if (strncmp(buffer, "APPROVEREQUEST ", 15) == 0) {
                // APPROVEREQUEST <filename> <user> <R|W>
                char filename[256], target[100]; 
                char type_char='R';
                if (sscanf(buffer+15, "%255s %99s %c", filename, target, &type_char) < 3) { 
                    send(client_sock_fd, "ERROR: Usage APPROVEREQUEST <file> <user> <R|W>\n", 49, 0); 
                }
                else if (type_char!='R' && type_char!='W') { 
                    send(client_sock_fd, "ERROR: Type must be R or W\n", 28, 0); 
                }
                else if (!check_file_exists(filename)) { 
                    send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                }
                else {
                    char owner[100];
                    if (!get_file_owner(filename, owner)) { 
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                    }
                    else if (strcmp(owner, registered_username)!=0) { 
                        send(client_sock_fd, "ERROR: Only owner can approve\n", 31, 0); 
                    }
                    else {
                        int idx = find_access_request_index(filename, target, type_char);
                        if (idx < 0) { 
                            send(client_sock_fd, "ERROR: Matching request not found\n", 35, 0); 
                        }
                        else {
                            // Grant access
                            const char *mode = (type_char=='W') ? "RW" : "R";
                            add_acl_entry(filename, target, mode);
                            remove_access_request_at(idx);
                            send(client_sock_fd, "APPROVEREQUEST_OK\n", 18, 0);
                            char lb[MAX_BUFFER]; 
                            snprintf(lb, sizeof(lb), "Owner '%s' approved %c for '%s' to '%s'", 
                                registered_username, type_char, filename, target); 
                            log_message("INFO", lb);
                        }
                    }
                }
            } else if (strncmp(buffer, "DENYREQUEST ", 12) == 0) {
                // DENYREQUEST <filename> <user> <R|W>
                char filename[256], target[100]; 
                char type_char='R';
                if (sscanf(buffer+12, "%255s %99s %c", filename, target, &type_char) < 3) { 
                    send(client_sock_fd, "ERROR: Usage DENYREQUEST <file> <user> <R|W>\n", 46, 0); 
                }
                else if (type_char!='R' && type_char!='W') { 
                    send(client_sock_fd, "ERROR: Type must be R or W\n", 28, 0); 
                }
                else if (!check_file_exists(filename)) { 
                    send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                }
                else {
                    char owner[100];
                    if (!get_file_owner(filename, owner)) { 
                        send(client_sock_fd, "ERROR: File not found\n", 22, 0); 
                    }
                    else if (strcmp(owner, registered_username)!=0) { 
                        send(client_sock_fd, "ERROR: Only owner can deny\n", 28, 0); 
                    }
                    else {
                        int idx = find_access_request_index(filename, target, type_char);
                        if (idx < 0) { 
                            send(client_sock_fd, "ERROR: Matching request not found\n", 35, 0); 
                        }
                        else {
                            remove_access_request_at(idx);
                            send(client_sock_fd, "DENYREQUEST_OK\n", 15, 0);
                            char lb[MAX_BUFFER]; 
                            snprintf(lb, sizeof(lb), "Owner '%s' denied %c for '%s' to '%s'", 
                                registered_username, type_char, filename, target); 
                            log_message("INFO", lb);
                        }
                    }
                }
                
            } else {
                send_error(client_sock_fd, ERR_INVALID_COMMAND, buffer);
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

    // Remove from active sessions if authenticated
    if (is_authenticated) {
        remove_active_session(client_sock_fd);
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

void print_usage_nm(const char* program) {
    printf("Usage: %s [PORT]\n", program);
    printf("\n");
    printf("Arguments:\n");
    printf("  PORT  Port number to listen on (default: 8080)\n");
    printf("\n");
    printf("Environment Variables:\n");
    printf("  NM_PORT  Name Server port\n");
    printf("\n");
    printf("Examples:\n");
    printf("  %s       # Listen on default port 8080\n", program);
    printf("  %s 9090  # Listen on port 9090\n", program);
    printf("  NM_PORT=9090 %s  # Using environment variable\n", program);
}

int main(int argc, char* argv[]) {
    struct sockaddr_in nm_addr, client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    
    // Check for help flag
    if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        print_usage_nm(argv[0]);
        return 0;
    }
    
    // Configure port from environment or argument
    char* env_port = getenv("NM_PORT");
    if (env_port) {
        NM_PORT = atoi(env_port);
    }
    
    // Command line argument overrides environment
    if (argc >= 2) {
        NM_PORT = atoi(argv[1]);
    }
    
    printf("\n=== Name Server Starting ===\n");
    printf("  Port: %d\n", NM_PORT);
    printf("============================\n\n");
    
    // Register the signal handler for graceful termination (Ctrl+C)
    signal(SIGINT, handle_sigint);
    
    // Initialize hash table and load from disk
    init_hash_table();
    load_hash_table_from_disk();
    log_message("INFO", "Search optimization initialized (hash table + LRU cache)");
    
    // Load persisted access requests
    load_access_requests();
    
    // Load persisted folder locations
    load_file_locations();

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
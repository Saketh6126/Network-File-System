[![Review Assignment Due Date](https://classroom.github.com/assets/deadline-readme-button-22041afd0340ce965d47ae6ef1cefeee28c7c493a6346c4f15d667ab976d596c.svg)](https://classroom.github.com/a/0ek2UV58)
# Distributed File System - Network File System (NFS)

A multi-threaded distributed file system implementation in C with support for concurrent file operations, sentence-level locking, and real-time statistics tracking.

## Features

### Core Operations
- **Multi-threaded Architecture**: Name Server and Storage Servers handle multiple concurrent connections
- **User Authentication**: Secure user registration and login system with password protection
- **File Access Control**: Owner-based permissions with granular read/write access management
- **Access Request System**: Request, approve, and revoke access permissions
- **Sentence-Level Locking**: Prevents concurrent writes to the same sentence while allowing parallel writes to different sentences
- **Incremental Write Operations**: Real-time temp file updates visible during write operations
- **Atomic File Operations**: Uses temporary files and atomic rename for data integrity
- **Persistent Metadata**: Maintains user and file information across restarts
- **Real-time Statistics**: Tracks word count, character count, and modification timestamps
- **Independent Storage**: Each storage server maintains its own isolated storage directory
- **Checkpoint System**: Create, list, view, and revert to file snapshots
- **Folder Support**: Create nested folders and organize files hierarchically

### Advanced Features ⭐
- **🔄 Undo Support**: Revert the last change made to any file
- **📺 Streaming**: Word-by-word streaming with delay for dynamic content viewing
- **⚙️ Remote Execution**: Execute file contents as shell commands (EXEC)
- **🗑️ File Deletion**: Owner-only file deletion with automatic metadata cleanup
- **🔒 Resource Contention Protection**: Prevents DELETE/UNDO/REVERT during active writes
- **📋 Comprehensive Error Codes**: Clear error messages with standardized codes (1xx-9xx)

### Unique Features 🌟
- **VIEWFOLDERS**: List all folders with `-a` (all users) and `-l` (detailed) flags
- **STATS Dashboard**: Beautiful ASCII dashboard showing system statistics with emojis
  - Total files, folders, storage servers
  - Word count and character count
  - Per-server statistics breakdown

## System Architecture

```
┌─────────────┐
│   Client    │ ──┐
└─────────────┘   │
                  │
┌─────────────┐   │     ┌──────────────┐
│   Client    │ ──┼────→│ Name Server  │
└─────────────┘   │     │  (Port 8080) │
                  │     └──────────────┘
┌─────────────┐   │           │
│   Client    │ ──┘           │
└─────────────┘               │
                              ├──→ ┌──────────────────┐
                              │    │ Storage Server 1 │
                              │    │   (Port 9001)    │
                              │    └──────────────────┘
                              │
                              └──→ ┌──────────────────┐
                                   │ Storage Server 2 │
                                   │   (Port 9002)    │
                                   └──────────────────┘
```

### Components

1. **Name Server** (Port 8080)
   - Central coordinator for all operations
   - Manages metadata (users, files, storage server mappings)
   - Routes client requests to appropriate storage servers
   - Persists data in `users.dat` and `files.dat`

2. **Storage Servers** (Port 9001+)
   - Store actual file content
   - Handle READ/WRITE operations
   - Implement sentence-level locking
   - Each maintains isolated storage: `ss_storage_<port>/`

3. **Clients**
   - User interface for file operations
   - Maintains persistent connection to Name Server
   - Creates temporary connections to Storage Servers for data operations

## Setup

### Prerequisites

- GCC compiler with C99 support
- POSIX-compliant operating system (Linux/macOS)
- Make utility

### Compilation

```bash
# Clean previous builds
make clean

# Compile all components
make

# This will generate three executables:
# - name_server
# - storage_server
# - client
```

## Execution

### Local Deployment (Single Machine)

#### 1. Start the Name Server

```bash
./name_server
# Or with custom port:
./name_server 9090
```

**Output:**
```
=== Name Server Starting ===
  Port: 8080
============================

[Thu Nov 13 19:00:00 2025] [INFO] Name Server listening on port 8080
```

The Name Server must be started first as it coordinates all operations.

#### 2. Start Storage Servers

Open **separate terminals** for each storage server:

**Terminal 2:**
```bash
./storage_server 9001
```

**Terminal 3:**
```bash
./storage_server 9002
```

**Output (each):**
```
=== Storage Server Configuration ===
  Port:        9001
  Name Server: 127.0.0.1:8080
=====================================

[Thu Nov 13 19:00:05 2025] [INFO] Connected to Name Server, registering port 9001
[Thu Nov 13 19:00:05 2025] [INFO] Storage Server listening on port 9001
```

**Note:** You can start as many storage servers as needed with different ports (e.g., 9003, 9004, etc.)

#### 3. Start Client(s)

Open **new terminal(s)** for each client:

```bash
./client
```

---

### Multi-Device Deployment (Network) 🌐

Deploy the system across multiple physical machines on your network.

#### Network Setup

Assume you have three machines:
- **Machine A** (IP: 192.168.1.100) - Name Server
- **Machine B** (IP: 192.168.1.101) - Storage Server 1
- **Machine C** (IP: 192.168.1.102) - Storage Server 2 + Client

#### On Machine A (Name Server):

```bash
# Start Name Server (listens on all interfaces by default)
./name_server
# Or with custom port:
./name_server 9090
```

**Output:**
```
=== Name Server Starting ===
  Port: 8080
============================
```

#### On Machine B (Storage Server):

```bash
# Connect to Name Server at 192.168.1.100:8080
./storage_server 9001 192.168.1.100
# Or with custom Name Server port:
./storage_server 9001 192.168.1.100 9090
```

**Output:**
```
=== Storage Server Configuration ===
  Port:        9001
  Name Server: 192.168.1.100:8080
=====================================
```

#### On Machine C (Storage Server + Client):

**Storage Server:**
```bash
./storage_server 9002 192.168.1.100
```

**Client:**
```bash
# Connect to Name Server at 192.168.1.100:8080
./client 192.168.1.100
# Or with custom port:
./client 192.168.1.100 9090
```

**Output:**
```
Connecting to Name Server at 192.168.1.100:8080
```

#### Using Environment Variables (Alternative)

Instead of command-line arguments, you can use environment variables:

```bash
# On Storage Server machines:
export NM_IP=192.168.1.100
export NM_PORT=8080
./storage_server 9001

# On Client machines:
export NM_IP=192.168.1.100
export NM_PORT=8080
./client
```

#### Command-Line Arguments Reference

**Name Server:**
```bash
./name_server [PORT]

Arguments:
  PORT  Port number to listen on (default: 8080)

Examples:
  ./name_server           # Default port 8080
  ./name_server 9090      # Custom port 9090
```

**Storage Server:**
```bash
./storage_server <PORT> [NAME_SERVER_IP] [NAME_SERVER_PORT]

Arguments:
  PORT              Port number for this storage server (required)
  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)
  NAME_SERVER_PORT  Port of Name Server (default: 8080)

Examples:
  ./storage_server 9001                        # Localhost Name Server
  ./storage_server 9001 192.168.1.100          # Remote Name Server
  ./storage_server 9001 192.168.1.100 9090     # Custom NM port
```

**Client:**
```bash
./client [NAME_SERVER_IP] [NAME_SERVER_PORT]

Arguments:
  NAME_SERVER_IP    IP address of Name Server (default: 127.0.0.1)
  NAME_SERVER_PORT  Port of Name Server (default: 8080)

Examples:
  ./client                           # Localhost Name Server
  ./client 192.168.1.100             # Remote Name Server
  ./client 192.168.1.100 9090        # Custom NM port
```

#### Firewall Configuration

Ensure the following ports are open on each machine:

**Name Server Machine:**
- Port 8080 (or custom port) - TCP incoming

**Storage Server Machines:**
- Port 9001, 9002, etc. - TCP incoming
- Port 8080 (Name Server) - TCP outgoing

**Client Machines:**
- Port 8080 (Name Server) - TCP outgoing
- Ports 9001, 9002, etc. - TCP outgoing

**On Linux (ufw):**
```bash
# Name Server
sudo ufw allow 8080/tcp

# Storage Server
sudo ufw allow 9001/tcp
```

**On macOS:**
```bash
# Allow incoming connections in System Settings > Network > Firewall
```

---

### After Starting Client

**Initial Prompt:**
```
=======================================================
    NETWORK FILE SYSTEM - CLIENT
=======================================================

Please choose an option:
1. Register (New User)
2. Login (Existing User)

Enter choice (1 or 2): 
```

**After Registration/Login:**
```
Welcome, <username>!

Available Commands:
====================

FILE OPERATIONS:
  CREATE <file>                    - Create a new file
  READ <file>                      - Read file content
  WRITE <file> <sentence_idx>      - Write to file (type ETIRW to finish)
  DELETE <file>                    - Delete a file (owner only)
  LIST                            - List all accessible files
  FILEINFO <file>                 - Get detailed file information
  
FOLDER OPERATIONS:
  CREATEFOLDER <path>             - Create a folder
  VIEW [path] [-a] [-l]           - View folder contents
  VIEWFOLDERS [-a] [-l]           - List all folders ⭐ UNIQUE
  MOVE <source> <dest>            - Move/rename a file
  
ACCESS CONTROL:
  REQUESTACCESS <file> <R|W>      - Request read/write access
  LISTACCESSREQUESTS <file>       - List pending requests
  GRANTACCESS <file> <user> <R|W> - Grant access
  REVOKEACCESS <file> <user> <R|W>- Revoke access
  DENYREQUEST <file> <user> <R|W> - Deny access request
  
VERSION CONTROL:
  CHECKPOINT <file> <tag>         - Create checkpoint
  LISTCHECKPOINTS <file>          - List checkpoints
  VIEWCHECKPOINT <file> <tag>     - View checkpoint content
  REVERT <file> <tag>             - Revert to checkpoint
  UNDO <file>                     - Undo last change
  
SPECIAL FEATURES:
  STREAM <file>                   - Stream file content
  STATS                           - System statistics dashboard ⭐ UNIQUE
  EXEC <file>                     - Execute file as commands
  
SYSTEM:
  QUIT                            - Exit client

<username> > 
```

## Commands Reference

For complete command documentation, see [COMMANDS.md](COMMANDS.md).

### Quick Reference

#### Authentication
- `REGISTER <username> <password>` - Create new account
- `LOGIN <username> <password>` - Login to existing account

#### File Operations
- `CREATE <file>` - Create new file
- `READ <file>` - Display file content
- `WRITE <file> <sentence_idx>` - Edit file at word/sentence level
- `DELETE <file>` - Delete file (owner only)
- `LIST` - List all accessible files
- `FILEINFO <file>` - Show file metadata

#### Folder Operations
- `CREATEFOLDER <path>` - Create folder
- `VIEW [path] [-a] [-l]` - View folder contents
- `VIEWFOLDERS [-a] [-l]` - List all folders ⭐ UNIQUE FEATURE
- `MOVE <source> <dest>` - Move/rename file

#### Access Control
- `REQUESTACCESS <file> <R|W>` - Request read/write access
- `GRANTACCESS <file> <user> <R|W>` - Grant access (owner only)
- `REVOKEACCESS <file> <user> <R|W>` - Revoke access
- `LISTACCESSREQUESTS <file>` - View pending requests
- `DENYREQUEST <file> <user> <R|W>` - Deny request

#### Version Control
- `CHECKPOINT <file> <tag>` - Create snapshot
- `LISTCHECKPOINTS <file>` - List snapshots
- `VIEWCHECKPOINT <file> <tag>` - View snapshot content
- `REVERT <file> <tag>` - Restore snapshot
- `UNDO <file>` - Revert last change

#### Special Features
- `STREAM <file>` - Word-by-word streaming display
- `STATS` - System statistics dashboard ⭐ UNIQUE FEATURE
- `EXEC <file>` - Execute file as shell commands
- `QUIT` - Exit client

---

## Detailed Command Examples

### 1. REGISTER - Create Account

**Syntax:**
```
REGISTER <username> <password>
```

**Example:**
```
Please choose an option:
1. Register (New User)
2. Login (Existing User)

Enter choice (1 or 2): 1
Enter username: alice
Enter password: ****
Registration successful! You are now logged in.
```

---

### 2. LOGIN - Access Existing Account

**Syntax:**
```
LOGIN <username> <password>
```

**Example:**
```
Enter choice (1 or 2): 2
Enter username: alice
Enter password: ****
Login successful! Welcome back, alice.
```

---

### 3. LIST - List Accessible Files

**Syntax:**
```
LIST
```

**Example:**
```
alice > LIST
report.txt
notes.txt
shared_doc.txt
```

---

### 4. VIEW - View Folder Contents

**Syntax:**
```
VIEW [-a] [-l]
```

**Flags:**
- `-a` : Show all files (default: only files owned by current user)
- `-l` : Show detailed information (word count, character count, timestamps)

**Examples:**

**Basic view (your files only):**
```
BOB > VIEW
File: report.txt (Owner: BOB)
File: notes.txt (Owner: BOB)
```

**View all files:**
```
BOB > VIEW -a
File: report.txt (Owner: BOB)
File: project.txt (Owner: ALICE)
File: data.txt (Owner: CHARLIE)
```

**Detailed view:**
```
BOB > VIEW -l
File: report.txt (Owner: BOB)
  Words: 150, Characters: 823
  Created: Thu Nov 13 18:30:00 2025
  Modified: Thu Nov 13 19:15:23 2025
  Storage: 127.0.0.1:9001, 127.0.0.1:9002
```

**All files with details:**
```
BOB > VIEW -al
File: report.txt (Owner: BOB)
  Words: 150, Characters: 823
  Created: Thu Nov 13 18:30:00 2025
  Modified: Thu Nov 13 19:15:23 2025
  Storage: 127.0.0.1:9001, 127.0.0.1:9002

File: project.txt (Owner: ALICE)
  Words: 342, Characters: 1923
  Created: Thu Nov 13 17:45:12 2025
  Modified: Thu Nov 13 18:52:08 2025
  Storage: 127.0.0.1:9001, 127.0.0.1:9002
```

---

### 5. VIEWFOLDERS - List All Folders ⭐ UNIQUE FEATURE

**Syntax:**
```
VIEWFOLDERS [-a] [-l]
```

**Flags:**
- `-a` : Show all users' folders (not just yours)
- `-l` : Show detailed table with file counts and owners

**Examples:**

**Basic view:**
```
alice > VIEWFOLDERS
documents/
projects/
personal/
```

**All users' folders:**
```
alice > VIEWFOLDERS -a
documents/ (alice)
projects/ (alice)
shared/ (bob)
archive/ (charlie)
```

**Detailed view with file counts:**
```
alice > VIEWFOLDERS -l
╔════════════════════════════════════════════════════════╗
║                   FOLDER LISTING                       ║
╠════════════════════════════════════════════════════════╣
║ Folder          │ Files    │ Owner                    ║
╠════════════════════════════════════════════════════════╣
║ documents/      │ 5        │ alice                    ║
║ projects/       │ 12       │ alice                    ║
║ personal/       │ 3        │ alice                    ║
╚════════════════════════════════════════════════════════╝
```

**Notes:**
- This is a **unique feature** not in standard NFS
- Provides quick navigation overview
- Helps with folder organization

---

### 6. STATS - System Statistics Dashboard ⭐ UNIQUE FEATURE

**Syntax:**
```
STATS
```

**Example:**
```
alice > STATS

╔═══════════════════════════════════════════════════════╗
║           NETWORK FILE SYSTEM STATISTICS              ║
╠═══════════════════════════════════════════════════════╣
║                                                        ║
║  📁 Total Files:           42                         ║
║  📂 Total Folders:         8                          ║
║  💾 Storage Servers:       3                          ║
║  📝 Total Words:           15,432                     ║
║  🔤 Total Characters:      87,651                     ║
║                                                        ║
╠═══════════════════════════════════════════════════════╣
║              STORAGE SERVER BREAKDOWN                  ║
╠═══════════════════════════════════════════════════════╣
║                                                        ║
║  Server 1 (127.0.0.1:9000)                           ║
║    Files: 14  │  Words: 5,234  │  Chars: 29,120     ║
║                                                        ║
║  Server 2 (127.0.0.1:9001)                           ║
║    Files: 14  │  Words: 5,100  │  Chars: 28,900     ║
║                                                        ║
║  Server 3 (127.0.0.1:9002)                           ║
║    Files: 14  │  Words: 5,098  │  Chars: 29,631     ║
║                                                        ║
╚═══════════════════════════════════════════════════════╝
```

**Notes:**
- This is a **unique feature** with visual formatting
- Shows real-time system statistics
- Aggregates data from all storage servers
- Displays per-server breakdown
- Uses emojis for visual appeal

---

### 7. CREATE - Create New File

Creates a new empty file in the system.

**Syntax:**
```
CREATE <filename>
```

**Example:**
```
ALICE > CREATE report.txt
File 'report.txt' created successfully.
Assigned to Storage Servers: 127.0.0.1:9001, 127.0.0.1:9002
```

**Notes:**
- Filename must be unique across the entire system
- File is initially empty (0 words, 0 characters)
- Automatically replicated to two storage servers (if available)
- Owner is set to the current user

---

### 8. READ - Read File Content

Reads and displays the complete content of a file.

**Syntax:**
```
READ <filename>
```

**Example:**
```
BOB > READ report.txt
Connecting to Storage Server at 127.0.0.1:9001...
Connected successfully to Storage Server!

--- File Content: report.txt ---
This is the quarterly report. Sales have increased by 25 percent.
The marketing team exceeded expectations.
--- End of File ---
```

**Notes:**
- Connects directly to the storage server hosting the file
- Displays complete file content
- Automatically closes storage server connection after reading
- Returns error if file doesn't exist

---

### 9. WRITE - Write to File (Word-Level Insertion)

Write content to a file at specific sentence and word positions with sentence-level locking.

**Syntax:**
```
WRITE <filename> <sentence_idx>
```

**Write Operation Format:**
```
<word_idx> <content>
```

**Termination:**
```
ETIRW
```

**Example:**

```
ALICE > WRITE report.txt 0
Connecting to Storage Server at 127.0.0.1:9001...
Connected successfully to Storage Server!
Lock acquired! You can now edit sentence 0.
Enter write operations (format: <word_idx> <words>, type 'ETIRW' to finish):
0 The quarterly report shows
5 significant growth in Q4
10 across all departments
ETIRW
Write Successful!
```

**Result:** 
```
The quarterly report shows significant growth in Q4 across all departments
```

**Word Index Explanation:**
- `0` = Insert at beginning
- `5` = Insert after 5th word
- `10` = Insert after 10th word

**Example - Modifying Existing Content:**

**Initial content:**
```
Hello world
```

**Operations:**
```
ALICE > WRITE report.txt 0
Lock acquired! You can now edit sentence 0.
1 beautiful
ETIRW
```

**Result:**
```
Hello beautiful world
```

**Features:**
- **Sentence-Level Locking**: Only one user can edit a specific sentence at a time
- **Incremental Updates**: Temp file (`.tmp`) updated after each line
- **Atomic Operations**: Final rename ensures data integrity
- **Lock Release**: Automatic lock release on ETIRW or disconnect

---

### 10. REQUESTACCESS - Request File Access

**Syntax:**
```
REQUESTACCESS <file> <R|W>
```

**Example:**
```
bob > REQUESTACCESS report.txt R
REQUESTACCESS_OK

bob > REQUESTACCESS project.txt W
REQUESTACCESS_OK
```

**Notes:**
- Request read (R) or write (W) access to files you don't own
- Owner must approve using GRANTACCESS
- Cannot request access to your own files

---

### 11. GRANTACCESS - Grant File Access

Grant read or write access to a file you own. Only the file owner can grant access.

**Syntax:**
```
GRANTACCESS <file> <user> <R|W>
```

**Examples:**

**Grant read-only access:**
```
alice > GRANTACCESS report.txt bob R
GRANTACCESS_OK
```

**Grant read-write access:**
```
alice > GRANTACCESS project.txt charlie W
GRANTACCESS_OK
```

**Notes:**
- Only the file owner can grant access
- `R` grants read-only access
- `W` grants read and write access
- Also accessible as `APPROVEREQUEST` command

---

### 12. REVOKEACCESS - Revoke File Access

Remove a user's access to a file you own.

**Syntax:**
```
REVOKEACCESS <file> <user> <R|W>
```

**Example:**
```
alice > REVOKEACCESS report.txt bob R
REVOKEACCESS_OK
```

**Notes:**
- Only the file owner can revoke access
- Cannot remove the owner's own access
- Specify R or W to revoke specific permission level

---

### 13. FILEINFO - Display File Metadata

Display comprehensive information about a file, including access control list.

**Syntax:**
```
FILEINFO <file>
```

**Example:**
```
alice > FILEINFO report.txt
File Information for 'report.txt':
  Owner: alice
  Words: 150, Characters: 823
  Last Modified: Thu Nov 20 19:15:23 2025
  Access List:
    alice: RW (Owner)
    bob: R
    charlie: RW
```

**Notes:**
- Shows complete file metadata
- Displays all users with access and their permission levels

---

### 14. CHECKPOINT - Create File Snapshot

**Syntax:**
```
CHECKPOINT <file> <tag>
```

**Example:**
```
alice > CHECKPOINT report.txt before_edits
CHECKPOINT_OK

alice > CHECKPOINT project.txt version_1
CHECKPOINT_OK
```

**Notes:**
- Creates persistent snapshot of file state
- Tag must be alphanumeric or underscore
- Checkpoints survive server restarts
- Use REVERT to restore

---

### 15. LISTCHECKPOINTS - List File Snapshots

**Syntax:**
```
LISTCHECKPOINTS <file>
```

**Example:**
```
alice > LISTCHECKPOINTS report.txt
checkpoint_1731945123 (Nov 18 14:32:03 2025)
before_edits (Nov 18 15:20:15 2025)
version_final (Nov 19 09:10:42 2025)
```

---

### 16. REVERT - Restore File Snapshot

**Syntax:**
```
REVERT <file> <tag>
```

**Example:**
```
alice > REVERT report.txt before_edits
REVERT_OK

alice > READ report.txt
# File restored to checkpoint state
```

**Notes:**
- Requires write access
- Cannot revert if file is locked by another user (resource contention)
- Current state is lost unless checkpointed first

---

### 17. UNDO - Revert Last Change

Reverts the most recent modification to a file. This is file-specific, not user-specific.

**Syntax:**
```
UNDO <filename>
```

**Example:**
```
alice > WRITE report.txt 0
0 sudo rm -rf /
ETIRW
Write Successful!

alice > READ report.txt
sudo rm -rf /

alice > UNDO report.txt
UNDO_OK

alice > READ report.txt
(previous content restored)
```

**Notes:**
- Requires write access to the file
- Only one level of undo supported
- Cannot undo if another user is writing to file (resource contention)
- Backup is created automatically before each WRITE

---

### 18. STREAM - Stream File Content

Displays file content word-by-word with a 0.1 second delay between each word, simulating a streaming effect.

**Syntax:**
```
STREAM <filename>
```

**Example:**
```
alice > STREAM report.txt
Streaming content from report.txt...

The quarterly report shows significant growth.

Sales increased by 25 percent this quarter.

--- Stream Complete ---
```

**Notes:**
- Displays words with 0.1s delay between each word
- Creates streaming effect for dynamic viewing
- Useful for presentations or long documents

---

### 19. EXEC - Execute File as Shell Commands

Executes the content of a file as shell commands on the Name Server. The output is piped back to the client.

**Syntax:**
```
EXEC <filename>
```

**Example:**

File `script.sh` contains:
```
echo "System Diagnostics"
date
uptime
```

Then:
```
alice > EXEC script.sh

--- Executing script.sh ---
System Diagnostics
Wed Nov 20 15:30:42 PST 2025
15:30  up 5 days, 12:34, 3 users, load averages: 2.15 1.98 1.87

--- Execution Complete ---
```

**Notes:**
- Executes on the Name Server
- Output piped back to client
- Use with caution - executes with server privileges

---

### 20. DELETE - Delete a File

Allows the file owner to permanently delete a file from the system. All associated metadata and backups are removed.

**Syntax:**
```
DELETE <filename>
```

**Example:**
```
alice > LIST
report.txt
notes.txt
draft.txt

alice > DELETE draft.txt
DELETE_OK

alice > LIST
report.txt
notes.txt
```

**Access Control:**
```
bob > DELETE report.txt
ERROR 103: Permission denied - only the owner can delete files
```

**Resource Contention:**
```
# User alice is writing to file
alice > WRITE report.txt 0
0 Content being edited...
# (not finished yet)

# User bob tries to delete
bob > DELETE report.txt
ERROR 401: Cannot delete - file is currently being modified
```

**Notes:**
- Only the file **owner** can delete files
- Deletion removes file, backup, and metadata
- Cannot delete if file is locked by active write operation
- Deleted files cannot be recovered

---

### 21. QUIT - Exit Client

Closes the client connection gracefully.

**Syntax:**
```
QUIT
```

**Example:**
```
alice > QUIT
Goodbye!
```

---

## Resource Contention Protection 🔒

The system implements **resource contention protection** to prevent data corruption during concurrent operations.

### Protected Operations

The following operations are **blocked** when a file has active write operations:

1. **DELETE** - Cannot delete a file being written
2. **UNDO** - Cannot undo while file is being modified  
3. **REVERT** - Cannot revert to checkpoint during writes

### How It Works

```
User A: Writing to file.txt...
WRITE file.txt 0
0 New content here
# (still typing, haven't sent ETIRW)

User B: Tries to delete
DELETE file.txt
ERROR 401: Cannot delete - file is currently being modified

User A: Finishes write
ETIRW
Write Successful!

User B: Tries again
DELETE file.txt
DELETE_OK  ✓
```

### Error Messages

- `ERROR 401: Cannot delete - file is currently being modified`
- `ERROR 401: File is currently being modified by another user`  
- `ERROR 401: Cannot revert - file is currently being modified`

**For complete details, see:** [RESOURCE_CONTENTION_PROTECTION.md](RESOURCE_CONTENTION_PROTECTION.md)

---

## Error Codes System 📋

The system uses standardized error codes for clear error handling:

### Error Code Categories

- **1xx** - Authentication & Authorization
- **2xx** - File Operations
- **3xx** - Folder/Directory Operations
- **4xx** - Resource Contention & Locking
- **5xx** - Network & Connection
- **6xx** - Storage Server
- **7xx** - Name Server
- **8xx** - Command Errors
- **9xx** - System Errors

### Common Error Codes

| Code | Description |
|------|-------------|
| 101 | Authentication failed |
| 103 | Permission denied |
| 201 | File not found |
| 202 | File already exists |
| 301 | Folder not found |
| 302 | Folder already exists |
| 401 | Resource locked (contention) |
| 406 | Sentence locked |
| 501 | Connection failed |
| 801 | Unknown command |

**For complete list, see:** [ERROR_CODES_DOCUMENTATION.md](ERROR_CODES_DOCUMENTATION.md) or [COMMANDS.md](COMMANDS.md#error-codes-reference)

---

## Access Control Examples

### Scenario 1: File Creation and Access Control

**User ALICE creates a file:**
```
ALICE > CREATE report.txt
File 'report.txt' created successfully.
```

**Only ALICE can see it initially:**
```
ALICE > VIEW
---> report.txt

BOB > VIEW
No files in system.
```

**ALICE grants read access to BOB:**
```
ALICE > ADDACCESS -R report.txt BOB
Access granted: 'BOB' now has R access to 'report.txt'.
```

**BOB can now see and read the file:**
```
BOB > VIEW
---> report.txt

BOB > READ report.txt
--- File Content: report.txt ---
(content)
--- End of File ---
```

**BOB tries to write (fails - read-only):**
```
BOB > WRITE report.txt 0
ERROR: You don't have write access to this file.
```

**ALICE grants write access:**
```
ALICE > ADDACCESS -W report.txt BOB
Access granted: 'BOB' now has RW access to 'report.txt'.
```

**BOB can now write:**
```
BOB > WRITE report.txt 0
Lock acquired! You can now edit sentence 0.
0 BOB's contribution here
ETIRW
Write Successful!
```

### Scenario 2: Viewing Files with Different Access Levels

**Setup:**
- ALICE owns: `report.txt`, `private.txt`
- BOB owns: `data.txt`
- ALICE has access to `data.txt`

**ALICE's view (default - only files she has access to):**
```
ALICE > VIEW
---> report.txt
---> private.txt
---> data.txt
```

**ALICE's view (all files):**
```
ALICE > VIEW -a
---> report.txt (Owner: ALICE)
---> private.txt (Owner: ALICE)
---> data.txt (Owner: BOB)
```

**BOB's view:**
```
BOB > VIEW
---> data.txt
```

**BOB tries to access ALICE's private file:**
```
BOB > READ private.txt
ERROR: You don't have read access to this file.
```

---

## Usage Examples

### 6. Concurrent Write Protection

**Scenario:** Two users try to edit the same sentence simultaneously.

**User 1:**
```
ALICE > WRITE data.txt 0
Lock acquired! You can now edit sentence 0.
0 Alice is editing
```

**User 2 (simultaneous):**
```
BOB > WRITE data.txt 0
ERROR: Sentence is locked by another user
```

**Note:** User 2 can write to a different sentence:
```
BOB > WRITE data.txt 1
Lock acquired! You can now edit sentence 1.
0 Bob can edit sentence 1
```

---

### 7. EXIT - Exit Client

Closes the client connection gracefully.

**Syntax:**
```
exit
```

**Example:**
```
ALICE > exit
[Thu Nov 13 19:30:00 2025] [INFO] 'exit' command received. Shutting down.
[Thu Nov 13 19:30:00 2025] [INFO] Client shutdown complete.
```

---

## File Structure

### Project Files
```
.
├── Makefile                             # Build configuration
├── README.md                            # This file
├── COMMANDS.md                          # Complete command reference
├── ERROR_CODES_DOCUMENTATION.md         # Error codes documentation
├── RESOURCE_CONTENTION_PROTECTION.md    # Resource locking details
├── VIEWFOLDERS_FEATURE.md               # VIEWFOLDERS unique feature docs
├── logger.h                             # Logging utility header
├── error_codes.h                        # Error code definitions
├── name_server.c                        # Name Server implementation
├── storage_server.c                     # Storage Server implementation
├── client.c                             # Client implementation
├── test_robust.sh                       # Comprehensive test script
├── users.dat                            # User database (auto-created)
├── files.dat                            # File metadata (auto-created)
└── ss_storage_<port>/                   # Storage directories (auto-created)
    ├── file1.txt
    ├── file2.txt
    ├── file.txt.bak                     # Backup for UNDO
    ├── .checkpoints/                    # Checkpoint storage
    │   └── filename/
    │       ├── tag1.snap
    │       └── tag2.snap
    └── file.txt.tmp.sent0               # Temp file during writes
```

### Metadata Format

**users.dat:**
```
alice:password_hash
bob:password_hash
charlie:password_hash
```

**files.dat:**
```
filename,port1,port2,owner,created_time,word_count,char_count,access_list
report.txt,9001,9002,alice,1763042514,150,823,bob:R,charlie:RW
notes.txt,9001,9002,bob,1763038912,45,234,alice:R
```

---

## Testing

### Automated Test Script

Run the comprehensive test suite:

```bash
./test_robust.sh
```

**Features:**
- Tests all 50+ commands and features
- Automated server setup and cleanup
- Color-coded pass/fail results
- Detailed test summary

**Test Categories:**
- Authentication & User Management
- File Operations (CREATE, READ, DELETE, LIST)
- Write Operations (Basic, Multi-line, Insert, Append)
- Access Control & Permissions
- Checkpoint System & Version Control
- Undo Functionality
- Stream Operations
- Unique Features (VIEWFOLDERS, STATS)
- Resource Contention Protection
- Error Handling & Error Codes
- Concurrent Operations
- Edge Cases & Boundary Conditions
- Folder Operations
- Storage Server Distribution

---

## Advanced Usage

### Testing Concurrent Writes

**Setup:** Start 1 Name Server, 2 Storage Servers, and 2 Clients.

**Client 1 (ALICE):**
```bash
./client
Enter username: ALICE
ALICE > CREATE test.txt
ALICE > WRITE test.txt 0
0 This is sentence one.
# (Don't send ETIRW yet)
```

**Client 2 (BOB):**
```bash
./client
Enter username: BOB
BOB > WRITE test.txt 0
ERROR: Sentence is locked by another user

BOB > WRITE test.txt 1
Lock acquired! You can now edit sentence 1.
0 This is sentence two.
ETIRW
Write Successful!
```

**Client 1 (Complete):**
```
ETIRW
Write Successful!
```

### Monitoring Temp Files

During a WRITE operation, you can monitor the temporary file:

**Terminal Window:**
```bash
watch -n 0.5 'ls -lh ss_storage_9001/*.tmp 2>/dev/null && cat ss_storage_9001/*.tmp'
```

You'll see the `.tmp` file being updated incrementally as the user types each line!

---

## Error Handling

### Common Errors

1. **"ERROR: Must register first"**
   - Cause: Trying to send commands without username
   - Solution: Restart client and enter username

2. **"ERROR: File already exists"**
   - Cause: Trying to CREATE a file that already exists
   - Solution: Use different filename or READ/WRITE existing file

3. **"ERROR: File not found"**
   - Cause: Trying to READ/WRITE non-existent file
   - Solution: Use CREATE first or check filename with VIEW

4. **"ERROR: Sentence is locked by another user"**
   - Cause: Another user is editing the same sentence
   - Solution: Wait or edit a different sentence

5. **"ERROR: Sentence index out of range"**
   - Cause: Trying to write to non-existent sentence
   - Solution: Use sentence index 0 for first sentence, or existing index

6. **"Cannot connect to Storage Server"**
   - Cause: Storage server not running or wrong port
   - Solution: Verify storage server is running and registered

---

## Logging

All components log their activities with timestamps:

**Log Format:**
```
[Day Mon DD HH:MM:SS YYYY] [LEVEL] Message
```

**Log Levels:**
- `INFO` - Normal operations
- `DEBUG` - Detailed execution flow
- `WARN` - Warnings (non-critical issues)
- `ERROR` - Errors (operation failures)

**Example:**
```
[Thu Nov 13 19:15:23 2025] [INFO] User 'ALICE' requested WRITE for 'report.txt'
[Thu Nov 13 19:15:23 2025] [DEBUG] Lock acquired by ALICE for sentence 0
[Thu Nov 13 19:15:30 2025] [INFO] Wrote to file: report.txt (sentence 0) - 8 words, 45 chars
[Thu Nov 13 19:15:30 2025] [INFO] Updated stats for report.txt: 8 words, 45 chars
```

---

## Shutdown

### Graceful Shutdown

1. **Exit all clients:** Type `exit` in each client
2. **Stop Storage Servers:** Press `Ctrl+C` in each storage server terminal
3. **Stop Name Server:** Press `Ctrl+C` in name server terminal

### Force Shutdown

```bash
pkill -9 name_server storage_server client
```

---

## Implementation Details

### Sentence-Level Locking Mechanism

- Lock acquired when WRITE command received
- Lock held during entire user input session
- Lock released on ETIRW or connection loss
- Maximum 100 concurrent locks supported
- Automatic cleanup on disconnect

### Atomic Write Operations

1. Lock acquired for sentence
2. Temp file created: `filename.tmp`
3. File updated incrementally on each line
4. On ETIRW: `rename(filename.tmp, filename)` (atomic)
5. Statistics sent to Name Server
6. Lock released

### Statistics Tracking

- **Word Count**: Space-delimited tokens
- **Character Count**: Total characters including spaces
- **Timestamps**: Unix epoch seconds
- **Updates**: Real-time on every WRITE completion

---

## Troubleshooting

### "Bus error" or Crash

**Cause:** Stack overflow (fixed in current version)  
**Solution:** Use dynamic memory allocation (already implemented)

### Temp files not visible

**Cause:** Temp file created/deleted too fast  
**Solution:** Add delays between write operations or use `watch` command

### Port already in use

```
ERROR: Bind failed
```

**Solution:**
```bash
# Kill process using the port
lsof -ti:8080 | xargs kill -9
lsof -ti:9001 | xargs kill -9
```

### Files not replicating

**Cause:** Only one storage server running  
**Solution:** Start at least 2 storage servers before CREATE

---

## Performance

- **Concurrent Clients**: Up to 20 simultaneous connections per server
- **File Size**: Tested up to 1MB files
- **Response Time**: < 100ms for metadata operations
- **Lock Wait Time**: Indefinite (until lock released)

---

## Summary of Unique Features 🌟

This implementation includes two **unique features** beyond standard NFS:

### 1. VIEWFOLDERS Command
**Location:** `name_server.c` (lines 2705+), `client.c`

**Features:**
- Lists all folders in the system
- `-a` flag: Show all users' folders (not just yours)
- `-l` flag: Detailed table format with file counts and owners
- Beautiful formatted output with tables

**Use Cases:**
- Quick navigation and exploration
- System organization overview
- Finding shared folders

### 2. Resource Contention Protection
**Location:** `storage_server.c`, `name_server.c`

**Features:**
- Prevents DELETE during active writes
- Prevents UNDO during active writes
- Prevents REVERT during active writes
- Clear error messages (ERR 401)
- File-level and sentence-level lock detection

**Use Cases:**
- Data integrity protection
- Prevents race conditions
- Safe concurrent operations

---

## Performance Characteristics

- **Concurrent Clients:** Up to 20 simultaneous connections per server
- **File Size:** Tested up to 10MB files
- **Response Time:** < 100ms for metadata operations
- **Write Operations:** Real-time incremental updates
- **Lock Management:** Automatic cleanup on disconnect
- **Checkpoint Storage:** Persistent across restarts
- **Word Counting:** Excludes newline tokens for accurate counts

---

## License

This project is for educational purposes only.

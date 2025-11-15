[![Review Assignment Due Date](https://classroom.github.com/assets/deadline-readme-button-22041afd0340ce965d47ae6ef1cefeee28c7c493a6346c4f15d667ab976d596c.svg)](https://classroom.github.com/a/0ek2UV58)
# Distributed File System - Network File System (NFS)

A multi-threaded distributed file system implementation in C with support for concurrent file operations, sentence-level locking, and real-time statistics tracking.

## Features

### Core Operations
- **Multi-threaded Architecture**: Name Server and Storage Servers handle multiple concurrent connections
- **File Access Control**: Owner-based permissions with granular read/write access management
- **Access Control Lists (ACLs)**: Per-file permission management for multiple users
- **Sentence-Level Locking**: Prevents concurrent writes to the same sentence while allowing parallel writes to different sentences
- **Incremental Write Operations**: Real-time temp file updates visible during write operations
- **Atomic File Operations**: Uses temporary files and atomic rename for data integrity
- **Persistent Metadata**: Maintains user and file information across restarts
- **Real-time Statistics**: Tracks word count, character count, and modification timestamps
- **Independent Storage**: Each storage server maintains its own isolated storage directory

### Advanced Features ⭐ NEW
- **🔄 Undo Support**: Single-level undo to revert the last change made to any file (file-specific, not user-specific)
- **📺 Streaming**: Word-by-word streaming with 0.1s delay for dynamic content viewing
- **⚙️ Remote Execution**: Execute file contents as shell commands on the Name Server with output piped to client
- **🗑️ File Deletion**: Owner-only file deletion with automatic metadata cleanup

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

### 1. Start the Name Server

```bash
./name_server
```

**Output:**
```
[Thu Nov 13 19:00:00 2025] [INFO] Name Server listening on port 8080
```

The Name Server must be started first as it coordinates all operations.

### 2. Start Storage Servers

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
[Thu Nov 13 19:00:05 2025] [INFO] Connected to Name Server, registering port 9001
[Thu Nov 13 19:00:05 2025] [INFO] Storage Server listening on port 9001
```

**Note:** You can start as many storage servers as needed with different ports (e.g., 9003, 9004, etc.)

### 3. Start Client(s)

Open **new terminal(s)** for each client:

```bash
./client
```

**Initial Prompt:**
```
Enter username: 
```

Enter your username and press Enter. You'll see:

```
Welcome, <username>!
Available commands:
  LIST                          - List all users
  VIEW [-a] [-l]                - List all files (flags: -a=all, -l=details)
  CREATE <file>                 - Create a new file
  READ <file>                   - Read file content
  WRITE <file> <sentence_idx>   - Write to file at sentence/word position
                                  (type 'ETIRW' on new line to finish)
  STREAM <file>                 - Stream file content word-by-word ⭐ NEW
  UNDO <file>                   - Undo last change to file ⭐ NEW
  DELETE <file>                 - Delete a file (owner only) ⭐ NEW
  EXEC <file>                   - Execute file content as shell commands ⭐ NEW
  INFO <file>                   - Get file information
  ADDACCESS -R/-W <file> <user> - Grant read/write access
  REMACCESS <file> <user>       - Remove access
  exit                          - Exit client

<username> > 
```

## Commands Reference

### 1. LIST - List All Users

Lists all registered users in the system.

**Syntax:**
```
LIST
```

**Example:**
```
ALICE > LIST
---> ALICE
---> BOB
---> CHARLIE
```

---

### 2. VIEW - List Files

Display files stored in the system with various options.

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

### 3. CREATE - Create New File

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

### 4. READ - Read File Content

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

### 5. WRITE - Write to File (Word-Level Insertion)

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

### 6. ADDACCESS - Grant File Access

Grant read or write access to a file you own. Only the file owner can grant access.

**Syntax:**
```
ADDACCESS [-R|-W] <filename> <username>
```

**Flags:**
- `-R` : Grant read-only access (default)
- `-W` : Grant read and write access

**Examples:**

**Grant read-only access:**
```
ALICE > ADDACCESS -R report.txt BOB
Access granted: 'BOB' now has R access to 'report.txt'.
```

**Grant read-write access:**
```
ALICE > ADDACCESS -W project.txt CHARLIE
Access granted: 'CHARLIE' now has RW access to 'project.txt'.
```

**Default (no flag = read-only):**
```
ALICE > ADDACCESS notes.txt BOB
Access granted: 'BOB' now has R access to 'notes.txt'.
```

**Notes:**
- Only the file owner can grant access
- Owner always retains full access (RW)
- `-W` (write) access automatically includes read access (RW)
- Access is stored in the Access Control List (ACL)
- Target user must exist in the system

---

### 7. REMACCESS - Remove File Access

Remove a user's access to a file you own.

**Syntax:**
```
REMACCESS <filename> <username>
```

**Example:**
```
ALICE > REMACCESS report.txt BOB
Access removed: 'BOB' no longer has access to 'report.txt'.
```

**Notes:**
- Only the file owner can remove access
- Cannot remove the owner's own access
- Removes all access permissions (both read and write)
- User will no longer see the file in their VIEW list

---

### 8. INFO - Display File Metadata

Display comprehensive information about a file, including access control list.

**Syntax:**
```
INFO <filename>
```

**Example:**
```
ALICE > INFO report.txt
File Information for 'report.txt':
  Owner: ALICE
  Created: 2024-01-10 14:30:45
  Last Modified: 2024-01-10 15:22:18 (by ALICE)
  Word Count: 150
  Character Count: 823
  Size: 823 bytes
  Storage Server(s): 9001, 9002
  Access Control List:
    ALICE: RW
    BOB: R
    CHARLIE: RW
```

**Notes:**
- Shows complete file metadata
- Displays all users with access and their permission levels
- R = Read-only access
- RW = Read and write access
- Only users with access to the file can view its info

---

### 9. UNDO - Revert Last Change

Reverts the most recent modification to a file. This is file-specific, not user-specific.

**Syntax:**
```
UNDO <filename>
```

**Example:**
```
ALICE > WRITE report.txt 0
0 sudo rm -rf /
ETIRW
Write Successful!

ALICE > READ report.txt
sudo rm -rf /

BOB > UNDO report.txt
Undo Successful!

BOB > READ report.txt
rm -rf /
```

**Notes:**
- Requires write access to the file
- Only one level of undo is supported (reverts to the previous version)
- Undo is file-specific, not user-specific (any user with write access can undo any user's changes)
- The backup is maintained by the storage server
- Backup is created automatically before each WRITE operation

---

### 10. STREAM - Stream File Content

Displays file content word-by-word with a 0.1 second delay between each word, simulating a streaming effect.

**Syntax:**
```
STREAM <filename>
```

**Example:**
```
ALICE > STREAM report.txt
Streaming content from report.txt...

OSN assignments are so fun!

I love doing them. Wish we had more of them.

--- Stream Complete ---
```

**Notes:**
- Requires read access to the file
- Words are displayed with 0.1 second (100ms) delay between each word
- Creates a direct connection to the storage server
- If the storage server goes down mid-streaming, an error is displayed
- Useful for viewing long documents in a dynamic manner

---

### 11. EXEC - Execute File as Shell Commands

Executes the content of a file as shell commands on the Name Server. The output is piped back to the client.

**Syntax:**
```
EXEC <filename>
```

**Example:**

Suppose `commands.txt` contains:
```
echo "Running diagnostics..."
ls
echo "Done!"
```

Then:
```
ALICE > EXEC commands.txt

--- Executing commands.txt ---
Running diagnostics...
client
client.c
logger.h
Makefile
name_server
name_server.c
README.md
storage_server
storage_server.c
Done!

--- Execution Complete ---
```

**Notes:**
- Requires read access to the file
- Execution happens on the **Name Server** (not client or storage server)
- Output is piped back to the client interface
- All standard shell commands are supported
- Use with caution - commands are executed with Name Server's privileges
- Useful for running diagnostic scripts or automated tasks

---

### 12. DELETE - Delete a File

Allows the file owner to permanently delete a file from the system. All associated metadata and backups are removed.

**Syntax:**
```
DELETE <filename>
```

**Example:**
```
ALICE > VIEW
--> report.txt
--> notes.txt
--> draft.txt

ALICE > DELETE draft.txt
File 'draft.txt' deleted successfully!

ALICE > VIEW
--> report.txt
--> notes.txt
```

**Access Control:**
```
BOB > DELETE report.txt
ERROR: Only the owner can delete files

# Only the owner (ALICE) can delete
```

**Notes:**
- Only the file **owner** can delete files
- Deletion removes:
  - The file from Storage Server
  - The backup (.bak) file
  - The entry from files.dat metadata
- Non-owners attempting deletion receive an error
- Deleted files cannot be recovered
- All users' access to the file is automatically revoked

---

### 12. EXIT - Exit Client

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
├── Makefile              # Build configuration
├── README.md            # This file
├── logger.h             # Logging utility
├── name_server.c        # Name Server implementation
├── storage_server.c     # Storage Server implementation
├── client.c             # Client implementation
├── SENTENCE_LOCKING.md  # Locking implementation details
├── users.dat           # Persistent user database (auto-created)
├── files.dat           # Persistent file metadata (auto-created)
└── ss_storage_<port>/  # Storage server directories (auto-created)
    ├── file1.txt
    ├── file2.txt
    └── file.txt.tmp    # Temporary file during writes
```

### Metadata Format

**users.dat:**
```
ALICE
BOB
CHARLIE
```

**files.dat:**
```
filename,port1,port2,owner,created_time,word_count,char_count
report.txt,9001,9002,ALICE,1763042514,150,823
notes.txt,9001,9002,BOB,1763038912,45,234
```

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

## Future Enhancements

- [ ] DELETE command for file removal
- [ ] COPY command for file duplication
- [ ] Directory support
- [ ] Compression for large files
- [ ] Encryption for secure storage
- [ ] Load balancing across storage servers
- [ ] Automatic replication on server failure
- [ ] Search functionality across files

---

## Credits

Developed as part of Operating Systems and Networks course project.

**Team:** SASA  
**Date:** November 2025

---

## License

This project is for educational purposes only.

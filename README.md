# Distributed File System

A distributed file system built in **C** that provides concurrent file access through a centralized **Name Server** and multiple **Storage Servers**. The system supports persistent storage, access control, concurrent clients, and efficient metadata lookup using hash maps.

## Architecture

### Client

The client provides the user interface for interacting with the distributed file system. Multiple clients can connect concurrently and perform file operations through the Name Server.

### Name Server (NM)

The Name Server acts as the central coordinator of the system. It maintains file-to-storage mappings, manages metadata and permissions, routes client requests to the appropriate Storage Server, and coordinates communication across the distributed system.

### Storage Server (SS)

Storage Servers are responsible for persistent file storage and retrieval. They handle concurrent read/write requests, enforce file-level synchronization, and serve data directly to clients for high-throughput operations.

## Supported Commands

### File Management

| Command             | Description                                                |
| ------------------- | ---------------------------------------------------------- |
| `VIEW [-a] [-l]`    | List accessible files or all files with optional metadata. |
| `CREATE <filename>` | Create a new empty file.                                   |
| `DELETE <filename>` | Delete a file (owner only).                                |
| `INFO <filename>`   | Display file metadata.                                     |

### File Access

| Command                              | Description                                                                           |
| ------------------------------------ | ------------------------------------------------------------------------------------- |
| `READ <filename>`                    | Read the complete contents of a file.                                                 |
| `WRITE <filename> <sentence_number>` | Edit a specific sentence in a file with sentence-level locking for concurrent writes. |
| `UNDO <filename>`                    | Revert the most recent modification to a file.                                        |
| `STREAM <filename>`                  | Stream file contents word-by-word with a short delay.                                 |
| `EXEC <filename>`                    | Execute the file contents as shell commands.                                          |

### Access Control

| Command                              | Description                            |
| ------------------------------------ | -------------------------------------- |
| `ADDACCESS -R <filename> <username>` | Grant read access to a user.           |
| `ADDACCESS -W <filename> <username>` | Grant read and write access to a user. |
| `REMACCESS <filename> <username>`    | Revoke all access for a user.          |

### User Management

| Command | Description                |
| ------- | -------------------------- |
| `LIST`  | List all registered users. |

## Key Features

* Concurrent client support
* Persistent distributed storage
* Fine-grained access control (read/write permissions)
* Sentence-level locking for concurrent writes
* Efficient file lookup using hash maps
* Direct client-to-storage server communication for data-intensive operations
* Comprehensive logging and error handling

## Dependencies

### Hashmap

Documentation: https://troydhanson.github.io/uthash/

Repository: https://github.com/troydhanson/uthash/

## Running the Project

### Name Server

```bash
make clean && make
./nm_server <ip> <client_port> <storage_server_port>
```

### Client

```bash
make clean && make
./client <nameserver_ip> <nameserver_client_port>
```

### Storage Server

Create an empty directory for this storage server instance before launching.

```bash
make clean && make
./storage_server <nameserver_ip> <nameserver_ss_port> <ss_nm_port> <storage_directory> <ss_client_port>
```

> **Note:** Use a unique set of ports for every Storage Server instance.


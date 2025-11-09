

#ifndef NM_LIBRARIES
#define NM_LIBRARIES

#define MAX_FILENAME_LEN 128
#define MAX_USERNAME_LEN 128
#define MAX_USERS 128

/* --- Standard C Library --- */
#include <stdio.h>    // Standard I/O (printf, fopen, perror)
#include <stdlib.h>   // Standard Utilities (malloc, free, exit, atoi)
#include <string.h>   // String Manipulation (strcpy, strcmp, memset, strtok)
#include <ctype.h>    // Character classification helpers (isdigit, isalpha)
#include <stdbool.h>  // Boolean type
#include <errno.h>    // For accessing the 'errno' global variable

/* --- Networking (TCP/IP Sockets) --- */
#include <sys/socket.h> // Core socket functions and structs (socket, bind, accept)
#include <netinet/in.h> // Internet protocol family (struct sockaddr_in, htons)
#include <arpa/inet.h>  // IP address conversion (inet_pton, inet_ntop)
#include <netdb.h> 
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

// Network database (getaddrinfo, gethostbyname)

/* --- File, System, and Time Operations --- */
#include <unistd.h>     // POSIX services (read, write, close, fork, usleep)
#include <sys/types.h>  // Basic system data types (pid_t, size_t)
#include <sys/stat.h>   // File metadata (stat)
#include <fcntl.h>      // File control (open)
#include <time.h>       // Time functions (time, ctime)
#include <sys/wait.h>   // For managing child processes (waitpid)
#include <sys/select.h>

/* --- Concurrency (Threads, Locks, Semaphores) --- */
#include <pthread.h>    // POSIX threads (pthread_create, pthread_mutex_lock)
#include <semaphore.h>  // POSIX semaphores (sem_init, sem_wait, sem_post)
#include <signal.h>     // Signal handling (signal, sigaction)

/*struct FileMetadata {
    char filename[MAX_FILENAME_LEN];
    char owner[MAX_USERNAME_LEN];
    char storage_server_ip[INET_ADDRSTRLEN];
    int storage_server_port;
    time_t created_at;
    time_t last_modified;
    size_t sentence_count;
    char last_accessed_by[MAX_USERNAME_LEN];
    AccessControl access_list[MAX_USERS];
    int version_number;
    bool is_locked;
    int locked_sentence_index;  // for write lock
    char locked_by[MAX_USERNAME_LEN];

    // This is the only line you need to add!
    UT_hash_handle hh; // Makes this struct hashable
};*/


#endif
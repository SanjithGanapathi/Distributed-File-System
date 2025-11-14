#ifndef NM_INTERNAL_H
#define NM_INTERNAL_H

#include "libraries.h"
#include "nm_utils.h"
#include "hashtable.h"

#define MAX_STORAGE_SERVERS 32
#define FILE_PERMISSION_OWNER 3

enum connection_type {
    CONN_CLIENT,
    CONN_STORAGE_SERVER
};

struct storage_server_entry {
    char ip[INET_ADDRSTRLEN];
    int nm_port;
    int client_port;
    bool active;
};

struct connection_ctx {
    int fd;
    enum connection_type type;
    bool registered;
    char client_username[MAX_USERNAME_LEN];
    struct storage_server_entry storage_info;
    ssize_t storage_registry_index;
    struct sockaddr_storage peer_addr;
    socklen_t peer_addr_len;
};

extern pthread_mutex_t g_file_table_lock;
extern struct HashTable *g_file_table;

#endif /* NM_INTERNAL_H */

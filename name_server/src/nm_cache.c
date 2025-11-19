#include "../include/nm_cache.h"
#include "../include/nm_internal.h"
#include "../include/hashtable.h"

#include <stdlib.h>
#include <string.h>

#define NM_CACHE_CAPACITY_DEFAULT 64

struct cache_entry {
    char filename[MAX_FILENAME_LEN];
    char ss_ip[INET_ADDRSTRLEN];
    int ss_client_port;
    int ss_nm_port;
    struct cache_entry *prev;
    struct cache_entry *next;
};

static struct cache_entry g_entries[NM_CACHE_CAPACITY_DEFAULT];
static struct cache_entry *g_head = NULL;
static struct cache_entry *g_tail = NULL;
static size_t g_capacity = NM_CACHE_CAPACITY_DEFAULT;
static size_t g_size = 0;
static pthread_mutex_t g_cache_lock = PTHREAD_MUTEX_INITIALIZER;

static void detach(struct cache_entry *node) {
    if (!node) return;
    if (node->prev) node->prev->next = node->next;
    if (node->next) node->next->prev = node->prev;
    if (g_head == node) g_head = node->next;
    if (g_tail == node) g_tail = node->prev;
    node->prev = node->next = NULL;
}

static void attach_front(struct cache_entry *node) {
    node->prev = NULL;
    node->next = g_head;
    if (g_head) g_head->prev = node;
    g_head = node;
    if (!g_tail) g_tail = node;
}

static struct cache_entry *find_entry(const char *filename) {
    struct cache_entry *cur = g_head;
    while (cur) {
        if (strcmp(cur->filename, filename) == 0) {
            return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

static void move_to_front(struct cache_entry *node) {
    if (!node || g_head == node) return;
    detach(node);
    attach_front(node);
}

static struct cache_entry *evict_if_needed(void) {
    if (g_size < g_capacity) return NULL;
    struct cache_entry *victim = g_tail;
    if (!victim) return NULL;
    detach(victim);
    g_size--;
    victim->filename[0] = '\0';
    return victim;
}

static struct cache_entry *allocate_entry(void) {
    for (size_t i = 0; i < g_capacity; ++i) {
        if (g_entries[i].filename[0] == '\0') {
            return &g_entries[i];
        }
    }
    return evict_if_needed();
}

int nm_cache_init(size_t capacity) {
    pthread_mutex_lock(&g_cache_lock);
    if (capacity == 0 || capacity > NM_CACHE_CAPACITY_DEFAULT) {
        capacity = NM_CACHE_CAPACITY_DEFAULT;
    }
    g_capacity = capacity;
    g_size = 0;
    g_head = g_tail = NULL;
    for (size_t i = 0; i < NM_CACHE_CAPACITY_DEFAULT; ++i) {
        g_entries[i].filename[0] = '\0';
        g_entries[i].ss_ip[0] = '\0';
        g_entries[i].ss_client_port = -1;
        g_entries[i].ss_nm_port = -1;
        g_entries[i].prev = g_entries[i].next = NULL;
    }
    pthread_mutex_unlock(&g_cache_lock);
    return 0;
}

void nm_cache_shutdown(void) {
    pthread_mutex_lock(&g_cache_lock);
    g_head = g_tail = NULL;
    g_size = 0;
    for (size_t i = 0; i < g_capacity; ++i) {
        g_entries[i].filename[0] = '\0';
    }
    pthread_mutex_unlock(&g_cache_lock);
}

void nm_cache_clear(void) {
    nm_cache_shutdown();
}

void nm_cache_invalidate(const char *filename) {
    if (!filename || !*filename) return;
    pthread_mutex_lock(&g_cache_lock);
    struct cache_entry *node = find_entry(filename);
    if (node) {
        detach(node);
        g_size--;
        node->filename[0] = '\0';
    }
    pthread_mutex_unlock(&g_cache_lock);
}

static int cache_lookup_locked(const char *filename,
                               char *out_ip,
                               size_t out_ip_len,
                               int *out_client_port,
                               int *out_nm_port) {
    struct cache_entry *node = find_entry(filename);
    if (!node) return -1;
    if (out_ip && out_ip_len > 0) {
        strncpy(out_ip, node->ss_ip, out_ip_len - 1);
        out_ip[out_ip_len - 1] = '\0';
    }
    if (out_client_port) *out_client_port = node->ss_client_port;
    if (out_nm_port) *out_nm_port = node->ss_nm_port;
    move_to_front(node);
    return 0;
}

static int cache_insert_locked(const char *filename,
                               const char *ss_ip,
                               int ss_client_port,
                               int ss_nm_port) {
    struct cache_entry *node = allocate_entry();
    if (!node) return -1;
    strncpy(node->filename, filename, sizeof(node->filename) - 1);
    node->filename[sizeof(node->filename) - 1] = '\0';
    strncpy(node->ss_ip, ss_ip, sizeof(node->ss_ip) - 1);
    node->ss_ip[sizeof(node->ss_ip) - 1] = '\0';
    node->ss_client_port = ss_client_port;
    node->ss_nm_port = ss_nm_port;
    attach_front(node);
    g_size++;
    return 0;
}

int nm_cache_resolve(const char *filename,
                     char *out_ip,
                     size_t out_ip_len,
                     int *out_client_port,
                     int *out_nm_port) {
    if (!filename || !*filename || !out_ip || out_ip_len == 0 || !out_client_port || !out_nm_port) {
        return -1;
    }

    pthread_mutex_lock(&g_cache_lock);
    if (cache_lookup_locked(filename, out_ip, out_ip_len, out_client_port, out_nm_port) == 0) {
        pthread_mutex_unlock(&g_cache_lock);
        return 0;
    }
    pthread_mutex_unlock(&g_cache_lock);

    pthread_mutex_lock(&g_file_table_lock);
    struct FileMetadata *meta = g_file_table ? ht_get(g_file_table, filename) : NULL;
    char ss_ip[INET_ADDRSTRLEN] = "";
    int ss_client_port = -1;
    int ss_nm_port = -1;
    if (meta && meta->storage_server_ip && meta->storage_server_ip[0]) {
        strncpy(ss_ip, meta->storage_server_ip, sizeof(ss_ip) - 1);
        ss_ip[sizeof(ss_ip) - 1] = '\0';
        ss_client_port = meta->ss_client_port;
        ss_nm_port = meta->ss_ns_port;
    }
    pthread_mutex_unlock(&g_file_table_lock);

    if (ss_ip[0] == '\0' || ss_client_port <= 0) {
        return -1;
    }

    pthread_mutex_lock(&g_cache_lock);
    cache_insert_locked(filename, ss_ip, ss_client_port, ss_nm_port);
    cache_lookup_locked(filename, out_ip, out_ip_len, out_client_port, out_nm_port);
    pthread_mutex_unlock(&g_cache_lock);
    return 0;
}

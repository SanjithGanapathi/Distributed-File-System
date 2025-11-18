#define _POSIX_C_SOURCE 200112L
#include "ss_history.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define NBUCKET 64
#define MAX_SNAPSHOTS 10

typedef struct SnapshotNode {
    char *data;
    size_t len;
    struct SnapshotNode *next;
} SnapshotNode;

typedef struct FileHistEntry {
    char filename[256];
    SnapshotNode *head;
    int count;
    struct FileHistEntry *next;
} FileHistEntry;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static FileHistEntry *g_buckets[NBUCKET];

static unsigned long hfn(const char *s) {
    unsigned long h = 5381; int c; while ((c = (unsigned char)*s++) != 0) h = ((h<<5)+h) + (unsigned long)c; return h;
}

int ss_history_init(void) {
    memset(g_buckets, 0, sizeof(g_buckets));
    return 0;
}

void ss_history_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < NBUCKET; ++i) {
        FileHistEntry *e = g_buckets[i];
        while (e) {
            SnapshotNode *n = e->head;
            while (n) {
                SnapshotNode *nx = n->next;
                free(n->data);
                free(n);
                n = nx;
            }
            FileHistEntry *ex = e->next;
            free(e);
            e = ex;
        }
        g_buckets[i] = NULL;
    }
    pthread_mutex_unlock(&g_mu);
}

static FileHistEntry* get_entry(const char *filename, int create) {
    unsigned long h = hfn(filename) % NBUCKET;
    FileHistEntry *e = g_buckets[h];
    while (e) { if (strcmp(e->filename, filename) == 0) return e; e = e->next; }
    if (!create) return NULL;
    e = (FileHistEntry*)calloc(1, sizeof(FileHistEntry));
    if (!e) return NULL;
    strncpy(e->filename, filename, sizeof(e->filename)-1);
    e->next = g_buckets[h];
    g_buckets[h] = e;
    return e;
}

int ss_history_push(const char *filename, const char *data, size_t len) {
    if (!filename || !data) return -1;
    pthread_mutex_lock(&g_mu);
    FileHistEntry *e = get_entry(filename, 1);
    if (!e) { pthread_mutex_unlock(&g_mu); return -1; }
    SnapshotNode *n = (SnapshotNode*)malloc(sizeof(SnapshotNode));
    if (!n) { pthread_mutex_unlock(&g_mu); return -1; }
    n->data = (char*)malloc(len + 1);
    if (!n->data) { free(n); pthread_mutex_unlock(&g_mu); return -1; }
    memcpy(n->data, data, len);
    n->data[len] = '\0';
    n->len = len;
    n->next = e->head;
    e->head = n;
    e->count += 1;
    if (e->count > MAX_SNAPSHOTS) {
        SnapshotNode *p = e->head; int idx = 1;
        while (p && idx < MAX_SNAPSHOTS) { p = p->next; idx++; }
        if (p) {
            SnapshotNode *tail = p->next;
            p->next = NULL;
            while (tail) { SnapshotNode *nx = tail->next; free(tail->data); free(tail); tail = nx; }
            e->count = MAX_SNAPSHOTS;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ss_history_pop(const char *filename, char **out_data, size_t *out_len) {
    if (!filename || !out_data) return -1;
    pthread_mutex_lock(&g_mu);
    FileHistEntry *e = get_entry(filename, 0);
    if (!e || !e->head) { pthread_mutex_unlock(&g_mu); return -2; }
    SnapshotNode *n = e->head;
    e->head = n->next;
    e->count -= 1;
    *out_data = n->data;
    if (out_len) *out_len = n->len;
    free(n);
    pthread_mutex_unlock(&g_mu);
    return 0;
}

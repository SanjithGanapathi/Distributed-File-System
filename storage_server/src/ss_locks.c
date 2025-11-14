#define _POSIX_C_SOURCE 200112L
#include "ss_locks.h"
#include <pthread.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

typedef struct SentenceLockNode {
    int sentence_no;
    int locked;
    uint64_t owner_id;
    int refcount;
    pthread_cond_t cv;
    struct SentenceLockNode *next;
} SentenceLockNode;

typedef struct FileEntry {
    char filename[256];
    SentenceLockNode *locks;
    int file_locked;
    uint64_t file_owner;
    int file_refcount;
    pthread_cond_t file_cv;
    int commit_locked;
    uint64_t commit_owner;
    int commit_refcount;
    pthread_cond_t commit_cv;
    struct FileEntry *next;
} FileEntry;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
#define NBUCKET 64
static FileEntry *g_buckets[NBUCKET];

static unsigned long hash_fn(const char *s) {
    unsigned long h = 5381;
    int c;
    while ((c = (unsigned char)*s++) != 0) h = ((h << 5) + h) + (unsigned long)c;
    return h;
}

static FileEntry* get_file_entry(const char *filename, int create) {
    unsigned long h = hash_fn(filename) % NBUCKET;
    FileEntry *e = g_buckets[h];
    while (e) {
        if (strcmp(e->filename, filename) == 0) return e;
        e = e->next;
    }
    if (!create) return NULL;
    e = (FileEntry*)calloc(1, sizeof(FileEntry));
    if (!e) return NULL;
    strncpy(e->filename, filename, sizeof(e->filename)-1);
    pthread_cond_init(&e->file_cv, NULL);
    pthread_cond_init(&e->commit_cv, NULL);
    e->next = g_buckets[h];
    g_buckets[h] = e;
    return e;
}

static SentenceLockNode* get_sentence_lock(FileEntry *fe, int sentence_no, int create) {
    SentenceLockNode *n = fe->locks;
    while (n) {
        if (n->sentence_no == sentence_no) return n;
        n = n->next;
    }
    if (!create) return NULL;
    n = (SentenceLockNode*)calloc(1, sizeof(SentenceLockNode));
    if (!n) return NULL;
    n->sentence_no = sentence_no;
    pthread_cond_init(&n->cv, NULL);
    n->next = fe->locks;
    fe->locks = n;
    return n;
}

int ss_locks_init(void) {
    memset(g_buckets, 0, sizeof(g_buckets));
    return 0;
}

void ss_locks_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < NBUCKET; ++i) {
        FileEntry *e = g_buckets[i];
        while (e) {
            SentenceLockNode *n = e->locks;
            while (n) {
                SentenceLockNode *nx = n->next;
                pthread_cond_destroy(&n->cv);
                free(n);
                n = nx;
            }
            pthread_cond_destroy(&e->file_cv);
            pthread_cond_destroy(&e->commit_cv);
            FileEntry *ex = e->next;
            free(e);
            e = ex;
        }
        g_buckets[i] = NULL;
    }
    pthread_mutex_unlock(&g_mu);
}

static int timedwait_ms(pthread_cond_t *cv, pthread_mutex_t *mu, int timeout_ms) {
    if (timeout_ms < 0) timeout_ms = 0;
    if (timeout_ms == 0) return 1;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000L; }
    int r = pthread_cond_timedwait(cv, mu, &ts);
    return r == 0 ? 0 : 1;
}

int ss_lock_write_acquire(const char *filename, int sentence_no, uint64_t owner_id, int timeout_ms) {
    if (!filename || sentence_no < 0 || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 1);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    while (fe->file_locked && fe->file_owner != owner_id) {
        if (timeout_ms == 0) { pthread_mutex_unlock(&g_mu); return -2; }
        int to = timedwait_ms(&fe->file_cv, &g_mu, timeout_ms);
        if (to) { pthread_mutex_unlock(&g_mu); return -2; }
    }
    SentenceLockNode *ln = get_sentence_lock(fe, sentence_no, 1);
    if (!ln) { pthread_mutex_unlock(&g_mu); return -3; }
    while (ln->locked && ln->owner_id != owner_id) {
        if (timeout_ms == 0) { pthread_mutex_unlock(&g_mu); return -2; }
        int to = timedwait_ms(&ln->cv, &g_mu, timeout_ms);
        if (to) { pthread_mutex_unlock(&g_mu); return -2; }
    }
    if (!ln->locked) {
        ln->locked = 1;
        ln->owner_id = owner_id;
        ln->refcount = 1;
    } else if (ln->owner_id == owner_id) {
        ln->refcount += 1;
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ss_lock_write_release(const char *filename, int sentence_no, uint64_t owner_id) {
    if (!filename || sentence_no < 0 || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 0);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    SentenceLockNode *ln = get_sentence_lock(fe, sentence_no, 0);
    if (!ln) { pthread_mutex_unlock(&g_mu); return -3; }
    if (!ln->locked || ln->owner_id != owner_id) { pthread_mutex_unlock(&g_mu); return -2; }
    if (ln->refcount > 1) {
        ln->refcount -= 1;
    } else {
        ln->locked = 0;
        ln->owner_id = 0;
        ln->refcount = 0;
        pthread_cond_signal(&ln->cv);
        pthread_cond_broadcast(&fe->file_cv);
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

void ss_lock_release_all(uint64_t owner_id) {
    if (owner_id == 0) return;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < NBUCKET; ++i) {
        for (FileEntry *e = g_buckets[i]; e; e = e->next) {
            for (SentenceLockNode *n = e->locks; n; n = n->next) {
                if (n->locked && n->owner_id == owner_id) {
                    n->locked = 0;
                    n->owner_id = 0;
                    n->refcount = 0;
                    pthread_cond_signal(&n->cv);
                }
            }
            if (e->file_locked && e->file_owner == owner_id) {
                e->file_locked = 0;
                e->file_owner = 0;
                e->file_refcount = 0;
                pthread_cond_broadcast(&e->file_cv);
            }
            if (e->commit_locked && e->commit_owner == owner_id) {
                e->commit_locked = 0;
                e->commit_owner = 0;
                e->commit_refcount = 0;
                pthread_cond_broadcast(&e->commit_cv);
            }
        }
    }
    pthread_mutex_unlock(&g_mu);
}

static int any_sentence_locked_by_other(FileEntry *fe, uint64_t owner_id) {
    for (SentenceLockNode *n = fe->locks; n; n = n->next) {
        if (n->locked && n->owner_id != owner_id) return 1;
    }
    return 0;
}

int ss_lock_file_acquire(const char *filename, uint64_t owner_id, int timeout_ms) {
    if (!filename || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 1);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    while ((fe->file_locked && fe->file_owner != owner_id) || any_sentence_locked_by_other(fe, owner_id)) {
        if (timeout_ms == 0) { pthread_mutex_unlock(&g_mu); return -2; }
        int to = timedwait_ms(&fe->file_cv, &g_mu, timeout_ms);
        if (to) { pthread_mutex_unlock(&g_mu); return -2; }
    }
    if (!fe->file_locked) {
        fe->file_locked = 1;
        fe->file_owner = owner_id;
        fe->file_refcount = 1;
    } else if (fe->file_owner == owner_id) {
        fe->file_refcount += 1;
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ss_lock_file_release(const char *filename, uint64_t owner_id) {
    if (!filename || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 0);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    if (!fe->file_locked || fe->file_owner != owner_id) { pthread_mutex_unlock(&g_mu); return -2; }
    if (fe->file_refcount > 1) {
        fe->file_refcount -= 1;
    } else {
        fe->file_locked = 0;
        fe->file_owner = 0;
        fe->file_refcount = 0;
        pthread_cond_broadcast(&fe->file_cv);
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ss_lock_commit_acquire(const char *filename, uint64_t owner_id, int timeout_ms) {
    if (!filename || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 1);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    while (fe->commit_locked && fe->commit_owner != owner_id) {
        if (timeout_ms == 0) { pthread_mutex_unlock(&g_mu); return -2; }
        int to = timedwait_ms(&fe->commit_cv, &g_mu, timeout_ms);
        if (to) { pthread_mutex_unlock(&g_mu); return -2; }
    }
    if (!fe->commit_locked) {
        fe->commit_locked = 1;
        fe->commit_owner = owner_id;
        fe->commit_refcount = 1;
    } else if (fe->commit_owner == owner_id) {
        fe->commit_refcount += 1;
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

int ss_lock_commit_release(const char *filename, uint64_t owner_id) {
    if (!filename || owner_id == 0) return -1;
    pthread_mutex_lock(&g_mu);
    FileEntry *fe = get_file_entry(filename, 0);
    if (!fe) { pthread_mutex_unlock(&g_mu); return -3; }
    if (!fe->commit_locked || fe->commit_owner != owner_id) { pthread_mutex_unlock(&g_mu); return -2; }
    if (fe->commit_refcount > 1) {
        fe->commit_refcount -= 1;
    } else {
        fe->commit_locked = 0;
        fe->commit_owner = 0;
        fe->commit_refcount = 0;
        pthread_cond_broadcast(&fe->commit_cv);
    }
    pthread_mutex_unlock(&g_mu);
    return 0;
}

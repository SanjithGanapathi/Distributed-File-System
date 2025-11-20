#define _POSIX_C_SOURCE 200112L
#include "ss_client.h"
#include "ss_net.h"
#include "ss_text.h"
#include "ss_locks.h"
#include "ss_history.h"
#include "ss_meta.h"
#include "log_common.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <ctype.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <pwd.h>
#include <grp.h>

typedef struct { ss_sock_t s; char storage_root[512]; } session_arg_t;

static pthread_mutex_t g_owner_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_owner_seq = 0;
static uint64_t alloc_owner_id(void) {
    pthread_mutex_lock(&g_owner_mu);
    uint64_t v = ++g_owner_seq;
    pthread_mutex_unlock(&g_owner_mu);
    return v;
}

static void trim(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r' || isspace((unsigned char)s[n-1]))) s[--n] = '\0';
}

static int check_file_exists(const char *root, const char *filename, ss_sock_t s) {
    if (!root || !filename || !*filename) {
        ss_send_line(s, "ERROR: FILE_NOT_FOUND");
        return -1;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, filename);
    struct stat st;
    if (stat(path, &st) != 0) {
        ss_send_line(s, "ERROR: FILE_NOT_FOUND");
        return -1;
    }
    return 0;
}

static int ensure_acl_permission(const char *root,
                                 const char *filename,
                                 const char *user,
                                 bool write,
                                 ss_sock_t s) {
    SSMeta meta;
    int mrc = ss_meta_load(root, filename, &meta);
    if (mrc != 0 && mrc != -2) {
        ss_send_line(s, "ERROR: IO_ERROR");
        return -1;
    }
    bool allowed = write ? ss_meta_user_can_write(&meta, user)
                         : ss_meta_user_can_read(&meta, user);
    if (!allowed) {
        ss_send_line(s, "ERROR: PERMISSION_DENIED");
        return -1;
    }
    return 0;
}

static int handle_read(ss_sock_t s, const char *root, const char *filename) {
    SSTextDoc doc; memset(&doc, 0, sizeof(doc));
    int tl = ss_text_load(root, filename, &doc);
    if (tl != 0) {
        if (tl == -2) ss_send_line(s, "ERROR: FILE_NOT_FOUND");
        else ss_send_line(s, "ERROR: IO_ERROR");
        return -1;
    }
    if (ss_send_line(s, "OK") != 0) { ss_text_free(&doc); return -1; }
    char *buf = NULL; size_t bl = 0;
    if (ss_text_to_string(&doc, &buf, &bl) == 0 && buf) {
        const size_t CHUNK = 2048;
        size_t sent = 0;
        if (bl == 0) {
            (void)ss_send_line(s, "");
        } else {
            while (sent < bl) {
                size_t n = bl - sent;
                if (n > CHUNK) n = CHUNK;
                char tmp[2100];
                if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
                memcpy(tmp, buf + sent, n);
                tmp[n] = '\0';
                (void)ss_send_line(s, tmp);
                sent += n;
            }
        }
        free(buf);
    } else {
        (void)ss_send_line(s, "");
    }
    (void)ss_send_line(s, "DONE");
    ss_text_free(&doc);
    return 0;
}

static int handle_stream(ss_sock_t s, const char *root, const char *filename) {
    SSTextDoc doc; memset(&doc, 0, sizeof(doc));
    int tl = ss_text_load(root, filename, &doc);
    if (tl != 0) {
        if (tl == -2) ss_send_line(s, "ERROR: FILE_NOT_FOUND");
        else ss_send_line(s, "ERROR: IO_ERROR");
        return -1;
    }
    if (ss_send_line(s, "OK") != 0) { ss_text_free(&doc); return -1; }
    for (int i = 0; i < doc.count; ++i) {
        SSSentence *sen = &doc.sentences[i];
        for (int w = 0; w < sen->count; ++w) {
            (void)ss_send_line(s, sen->words[w]);
            usleep(100000);
        }
    }
    (void)ss_send_line(s, "DONE");
    ss_text_free(&doc);
    return 0;
}

static int handle_undo(ss_sock_t s, const char *root, const char *filename) {
    uint64_t owner = alloc_owner_id();
    if (ss_lock_file_acquire(filename, owner, 5000) != 0) {
        ss_send_line(s, "ERROR: LOCK_BUSY");
        return -1;
    }
    char *snap = NULL; size_t slen = 0;
    int pr = ss_history_pop(filename, &snap, &slen);
    if (pr != 0) {
        ss_lock_file_release(filename, owner);
        ss_send_line(s, "ERROR: NO_HISTORY");
        return 1;
    }
    int wr = ss_text_write_file_atomic(root, filename, snap, slen);
    free(snap);
    if (wr == 0) {
        (void)ss_meta_touch_update(root, filename);
    }
    ss_lock_file_release(filename, owner);
    if (wr != 0) { ss_send_line(s, "ERROR: IO_ERROR"); return -1; }
    ss_send_line(s, "OK");
    return 0;
}

static void format_permissions(mode_t mode, char *buf, size_t cap) {
    if (!buf || cap < 11) return;
    buf[0] = S_ISDIR(mode) ? 'd' : (S_ISLNK(mode) ? 'l' : '-');
    buf[1] = (mode & S_IRUSR) ? 'r' : '-';
    buf[2] = (mode & S_IWUSR) ? 'w' : '-';
    buf[3] = (mode & S_IXUSR) ? 'x' : '-';
    buf[4] = (mode & S_IRGRP) ? 'r' : '-';
    buf[5] = (mode & S_IWGRP) ? 'w' : '-';
    buf[6] = (mode & S_IXGRP) ? 'x' : '-';
    buf[7] = (mode & S_IROTH) ? 'r' : '-';
    buf[8] = (mode & S_IWOTH) ? 'w' : '-';
    buf[9] = (mode & S_IXOTH) ? 'x' : '-';
    buf[10] = '\0';
}

static void format_size(off_t size, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (size < 1024) {
        snprintf(buf, cap, "%lld bytes", (long long)size);
    } else if (size < 1024 * 1024) {
        snprintf(buf, cap, "%.2f KB (%lld bytes)", size / 1024.0, (long long)size);
    } else if (size < 1024 * 1024 * 1024) {
        snprintf(buf, cap, "%.2f MB (%lld bytes)", size / (1024.0 * 1024.0), (long long)size);
    } else {
        snprintf(buf, cap, "%.2f GB (%lld bytes)", size / (1024.0 * 1024.0 * 1024.0), (long long)size);
    }
}

static void format_epoch(long long epoch, char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    if (epoch <= 0) {
        snprintf(buf, cap, "-");
        return;
    }
    time_t t = (time_t)epoch;
    struct tm tmv;
    if (!localtime_r(&t, &tmv)) {
        snprintf(buf, cap, "-");
        return;
    }
    strftime(buf, cap, "%Y-%m-%d %H:%M:%S", &tmv);
}

static size_t count_words_buffer(const char *data, size_t len) {
    if (!data || len == 0) return 0;
    size_t words = 0;
    int in_word = 0;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)data[i];
        if (isspace(c)) {
            if (in_word) in_word = 0;
        } else {
            if (!in_word) {
                words++;
                in_word = 1;
            }
        }
    }
    return words;
}

static int handle_info(ss_sock_t s, const char *root, const char *filename) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, filename);
    
    struct stat st;
    if (stat(path, &st) != 0) {
        ss_send_line(s, "ERROR: FILE_NOT_FOUND");
        return -1;
    }
    
    char line[2048];
    char size_str[128];
    char created_buf[64];
    char updated_buf[64];

    // Format size
    format_size(st.st_size, size_str, sizeof(size_str));

    // Send header
    snprintf(line, sizeof(line), "=== File Information: %s ===", filename);
    ss_send_line(s, line);
    
    // Gather filesystem-level metadata
    SSMeta meta; int mrc = ss_meta_load(root, filename, &meta);
    (void)mrc;
    const char *owner_name = meta.owner[0] ? meta.owner : "unknown";
    format_epoch(meta.created_at, created_buf, sizeof(created_buf));
    format_epoch(meta.updated_at, updated_buf, sizeof(updated_buf));

    // Compute content statistics
    long long char_count = (long long)st.st_size;
    size_t words = 0;
    char *data = NULL; size_t data_len = 0;
    if (ss_text_read_file(root, filename, &data, &data_len) == 0 && data) {
        words = count_words_buffer(data, data_len);
    }
    if (data) free(data);

    // Emit distributed filesystem metadata
    const char *ftype = S_ISREG(st.st_mode) ? "Regular File" :
                        S_ISDIR(st.st_mode) ? "Directory" :
                        S_ISLNK(st.st_mode) ? "Symbolic Link" : "Other";
    snprintf(line, sizeof(line), "Type:        %s", ftype);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Size:        %s", size_str);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Characters:  %lld", char_count);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Words:       %zu", words);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Owner:       %s", owner_name);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Version:     %llu", (unsigned long long)meta.version);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "ACL Enforce: %s", meta.enforce_acl ? "yes" : "no");
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "RW Users:    %s", meta.rw_users[0] ? meta.rw_users : "-");
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "RO Users:    %s", meta.ro_users[0] ? meta.ro_users : "-");
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Created At:  %s", created_buf);
    ss_send_line(s, line);
    snprintf(line, sizeof(line), "Updated At:  %s", updated_buf);
    ss_send_line(s, line);

    ss_send_line(s, "DONE");
    return 0;
}

static void* client_session(void *argp) {
    session_arg_t *arg = (session_arg_t*)argp;
    ss_sock_t s = arg->s;
    char storage_root[512];
    strncpy(storage_root, arg->storage_root, sizeof(storage_root)-1);
    storage_root[sizeof(storage_root)-1] = '\0';
    free(arg);

    log_info("DEBUG_CLIENT", "session thread started");
    char line[2048];
    char user_name[128] = "";
    for (;;) {
        int r = ss_recv_line(s, line, sizeof(line));
        if (r <= 0) { ss_net_close(s); return NULL; }
        trim(line);
        if (strncmp(line, "USER ", 5) == 0) {
            snprintf(user_name, sizeof(user_name), "%s", line + 5);
            if (ss_send_line(s, "OK") != 0) {
                ss_net_close(s);
                return NULL;
            }
            continue;
        }
        break;
    }
    if (!user_name[0]) snprintf(user_name, sizeof(user_name), "unknown");
    log_info("DEBUG_CLIENT", "received command line");

    if (strncmp(line, "READ ", 5) == 0) {
        const char *fn = line + 5;
        if (check_file_exists(storage_root, fn, s) != 0) { ss_net_close(s); return NULL; }
        if (ensure_acl_permission(storage_root, fn, user_name, false, s) != 0) { ss_net_close(s); return NULL; }
        handle_read(s, storage_root, fn);
        ss_net_close(s);
        return NULL;
    }
    if (strncmp(line, "STREAM ", 7) == 0) {
        const char *fn = line + 7;
        if (check_file_exists(storage_root, fn, s) != 0) { ss_net_close(s); return NULL; }
        if (ensure_acl_permission(storage_root, fn, user_name, false, s) != 0) { ss_net_close(s); return NULL; }
        handle_stream(s, storage_root, fn);
        ss_net_close(s);
        return NULL;
    }
    if (strncmp(line, "UNDO ", 5) == 0) {
        const char *fn = line + 5;
        if (check_file_exists(storage_root, fn, s) != 0) { ss_net_close(s); return NULL; }
        if (ensure_acl_permission(storage_root, fn, user_name, true, s) != 0) { ss_net_close(s); return NULL; }
        handle_undo(s, storage_root, fn);
        ss_net_close(s);
        return NULL;
    }
    if (strncmp(line, "INFO ", 5) == 0) {
        const char *fn = line + 5;
        if (check_file_exists(storage_root, fn, s) != 0) { ss_net_close(s); return NULL; }
        if (ensure_acl_permission(storage_root, fn, user_name, false, s) != 0) { ss_net_close(s); return NULL; }
        handle_info(s, storage_root, fn);
        ss_net_close(s);
        return NULL;
    }
    if (strncmp(line, "WRITE ", 6) == 0) {
        log_info("DEBUG_CLIENT", "WRITE command detected");
        char filename[256] = ""; int sentence_no = -1;
        if (sscanf(line + 6, "%255s %d", filename, &sentence_no) != 2) {
            ss_send_line(s, "ERROR: BAD_REQUEST");
            ss_net_close(s);
            return NULL;
        }
        log_info("DEBUG_CLIENT", "WRITE parsing OK, loading file");
        if (check_file_exists(storage_root, filename, s) != 0) { ss_net_close(s); return NULL; }
        if (ensure_acl_permission(storage_root, filename, user_name, true, s) != 0) { ss_net_close(s); return NULL; }
        SSTextDoc doc; memset(&doc, 0, sizeof(doc));
        int tl = ss_text_load(storage_root, filename, &doc);
        log_info("DEBUG_CLIENT", "ss_text_load returned");
        if (tl != 0) {
            if (tl == -2) ss_send_line(s, "ERROR: FILE_NOT_FOUND");
            else ss_send_line(s, "ERROR: IO_ERROR");
            ss_net_close(s);
            return NULL;
        }
        // Validate/append target sentence: allow appending a NEW sentence only when
        // sentence_no equals current count AND last sentence has a delimiter.
        if (sentence_no < 0) {
            ss_send_line(s, "ERROR: Sentence index out of range.");
            ss_text_free(&doc);
            ss_net_close(s);
            return NULL;
        }
        if (sentence_no > doc.count) {
            ss_send_line(s, "ERROR: Sentence index out of range.");
            ss_text_free(&doc);
            ss_net_close(s);
            return NULL;
        }
        if (sentence_no == doc.count) {
            int last_idx = doc.count - 1;
            if (last_idx < 0 || doc.sentences[last_idx].count == 0) {
                ss_send_line(s, "ERROR: Sentence index out of range.");
                ss_text_free(&doc);
                ss_net_close(s);
                return NULL;
            }
            if (doc.count >= 2 && doc.sentences[doc.count - 1].delim == 0) {
                ss_send_line(s, "ERROR: Sentence index out of range.");
                ss_text_free(&doc);
                ss_net_close(s);
                return NULL;
            }
            SSSentence ns; memset(&ns, 0, sizeof(ns));
            SSSentence *arr = (SSSentence*)realloc(doc.sentences, sizeof(SSSentence) * (doc.count + 1));
            if (!arr) {
                ss_send_line(s, "ERROR: NO_MEMORY");
                ss_text_free(&doc);
                ss_net_close(s);
                return NULL;
            }
            doc.sentences = arr;
            doc.sentences[doc.count] = ns;
            doc.count += 1;
        }
        uint64_t owner = alloc_owner_id();
        if (ss_lock_write_acquire(filename, sentence_no, owner, 5000) != 0) {
            ss_send_line(s, "ERROR: LOCK_BUSY");
            ss_text_free(&doc);
            ss_net_close(s);
            return NULL;
        }
        log_info("DEBUG_CLIENT", "sending OK to client");
        if (ss_send_line(s, "OK") != 0) {
            ss_lock_release_all(owner);
            ss_text_free(&doc);
            ss_net_close(s);
            return NULL;
        }
        log_info("DEBUG_CLIENT", "sent OK, entering write loop");
        for (;;) {
            int rr = ss_recv_line(s, line, sizeof(line));
            if (rr <= 0) {
                log_info("DEBUG_CLIENT", "write loop recv failed/closed");
                ss_lock_release_all(owner);
                ss_text_free(&doc);
                ss_net_close(s);
                return NULL;
            }
            trim(line);
            log_info("WRITE_UPDATE_RECV", line);
            if (strcmp(line, "ETIRW") == 0) {
                log_info("DEBUG_CLIENT", "ETIRW received, acquiring file lock for commit");
                if (ss_lock_file_acquire(filename, owner, 5000) != 0) {
                    ss_lock_release_all(owner);
                    ss_text_free(&doc);
                    ss_send_line(s, "ERROR: LOCK_BUSY");
                    ss_net_close(s);
                    return NULL;
                }
                log_info("DEBUG_CLIENT", "file lock acquired for commit");
                char *old = NULL; size_t old_len = 0;
                int rf = ss_text_read_file(storage_root, filename, &old, &old_len);
                {
                    char d[128]; snprintf(d, sizeof(d), "read_file rc=%d old_len=%zu", rf, old_len);
                    log_info("DEBUG_COMMIT", d);
                }
                if (rf != 0) { old = strdup(""); old_len = 0; }
                if (old) {
                    int pr = ss_history_push(filename, old, old_len);
                    {
                        char d[128]; snprintf(d, sizeof(d), "history_push rc=%d", pr);
                        log_info("DEBUG_COMMIT", d);
                    }
                    free(old);
                }
                log_info("DEBUG_CLIENT", "starting commit");
                int cr = ss_text_commit(&doc, storage_root, filename);
                {
                    char d[64]; snprintf(d, sizeof(d), "commit rc=%d", cr);
                    log_info("DEBUG_COMMIT", d);
                }
                ss_lock_file_release(filename, owner);
                ss_lock_release_all(owner);
                ss_text_free(&doc);
                if (cr == 0) {
                    (void)ss_meta_touch_update(storage_root, filename);
                    ss_send_line(s, "OK");
                } else {
                    ss_send_line(s, "ERROR: COMMIT_FAIL");
                }
                ss_net_close(s);
                return NULL;
            }
            int idx = -1; int pos = 0;
            if (sscanf(line, "%d %n", &idx, &pos) >= 1) {
                if (idx <= 0) {
                    ss_lock_release_all(owner);
                    ss_text_free(&doc);
                    ss_send_line(s, "ERROR: Word index out of range.");
                    ss_net_close(s);
                    return NULL;
                }
                SSSentence *sen = &doc.sentences[sentence_no];
                const char *content = line + pos;
                while (*content == ' ') content++;
                if (!content) content = "";
                size_t content_len = strlen(content);

                // Bounds: allow 1 .. count+1 (idx==count+1 means append at end)
                if (idx > sen->count + 1) {
                    ss_lock_release_all(owner);
                    ss_text_free(&doc);
                    ss_send_line(s, "ERROR: Word index out of range.");
                    ss_net_close(s);
                    return NULL;
                }

                // Compute insertion position (0-based) using BEFORE semantics with 1-based indices:
                // idx in [1..count] => insert before that word (pos0=idx-1)
                // idx==count+1 => append at end (pos0=count)
                int pos0 = 0;
                if (idx <= sen->count) pos0 = idx - 1;
                else /* idx == sen->count + 1 */ pos0 = sen->count;

                // Handle sentence delimiter in content: split at first . ! ?
                const char *pdelim = strpbrk(content, ".!?");
                if (pdelim) {
                    char delimc = *pdelim;
                    // left part without trailing spaces
                    const char *left = content;
                    size_t left_len = (size_t)(pdelim - content);
                    while (left_len > 0 && isspace((unsigned char)left[left_len-1])) left_len--;

                    if (left_len > 0) {
                        int ar = ss_text_apply_n(&doc, sentence_no, pos0, left, left_len);
                        if (ar != 0) {
                            ss_lock_release_all(owner);
                            ss_text_free(&doc);
                            ss_net_close(s);
                            return NULL;
                        }
                        // update local pointer after possible reallocation
                        sen = &doc.sentences[sentence_no];
                    }
                    // set delimiter on current sentence
                    sen->delim = delimc;

                    // prepare right part (trim leading spaces)
                    const char *right = pdelim + 1;
                    while (*right == ' ') right++;
                    size_t right_len = strlen(right);
                    if (right_len > 0) {
                        // ensure next sentence exists
                        if (sentence_no + 1 == doc.count) {
                            SSSentence ns; memset(&ns, 0, sizeof(ns));
                            SSSentence *arr = (SSSentence*)realloc(doc.sentences, sizeof(SSSentence) * (doc.count + 1));
                            if (!arr) {
                                ss_lock_release_all(owner);
                                ss_text_free(&doc);
                                ss_send_line(s, "ERROR: NO_MEMORY");
                                ss_net_close(s);
                                return NULL;
                            }
                            doc.sentences = arr;
                            doc.sentences[doc.count] = ns;
                            doc.count += 1;
                        }
                        // insert at beginning of the next sentence
                        int ar2 = ss_text_apply_n(&doc, sentence_no + 1, 0, right, right_len);
                        if (ar2 != 0) {
                            ss_lock_release_all(owner);
                            ss_text_free(&doc);
                            ss_net_close(s);
                            return NULL;
                        }
                    }
                } else {
                    int ar = ss_text_apply_n(&doc, sentence_no, pos0, content, content_len);
                    if (ar != 0) {
                        ss_lock_release_all(owner);
                        ss_text_free(&doc);
                        ss_net_close(s);
                        return NULL;
                    }
                }
            }
        }
    }

    ss_send_line(s, "ERROR: UNKNOWN_CMD");
    ss_net_close(s);
    return NULL;
}

int ss_client_server_run(uint16_t client_port, const char *storage_root) {
    if (!storage_root) return -1;
    ss_sock_t ls;
    if (ss_tcp_listen(client_port, 16, &ls) != 0) {
        log_error("CLIENT_LISTEN", "failed to bind/listen");
        return -1;
    }
    log_info("DEBUG_CLIENT", "locks and history init start");
    ss_locks_init();
    ss_history_init();
    log_info("DEBUG_CLIENT", "locks and history init done");

    char msg[128]; snprintf(msg, sizeof(msg), "listening client_port=%u", (unsigned)client_port);
    log_info("CLIENT_READY", msg);

    for (;;) {
        log_info("DEBUG_CLIENT", "accept loop iteration");
        ss_sock_t s; char ip[64] = {0}; uint16_t port = 0;
        if (ss_tcp_accept(ls, &s, ip, sizeof(ip), &port) != 0) {
            log_error("CLIENT_ACCEPT", "accept failed");
            continue;
        }
        log_info("DEBUG_CLIENT", "client connected, spawning session");
        session_arg_t *arg = (session_arg_t*)malloc(sizeof(*arg));
        if (!arg) { ss_net_close(s); continue; }
        arg->s = s;
        strncpy(arg->storage_root, storage_root, sizeof(arg->storage_root)-1);
        arg->storage_root[sizeof(arg->storage_root)-1] = '\0';
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 2 * 1024 * 1024);  // 2MB stack
        if (pthread_create(&th, &attr, client_session, (void*)arg) == 0) {
            pthread_attr_destroy(&attr);
            pthread_detach(th);
            log_info("DEBUG_CLIENT", "session thread spawned");
        } else {
            ss_net_close(s);
            free(arg);
        }
    }

    // never reached
    // ss_net_close(ls);
    // return 0;
}

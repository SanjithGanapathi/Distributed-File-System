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
#include <netdb.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "protocol_common.h"

/* feat: forward file content to replica SS after a successful commit.
 * Opens a fresh TCP connection to replica's NM port, sends PUSH_FILE.
 * Best-effort: logs failures but never fails the primary write. */
static void ss_replicate_to(const char *storage_root, const char *filename,
                             const char *replica_ip, int replica_nm_port) {
    if (!replica_ip || !replica_ip[0] || replica_nm_port <= 0) return;

    /* Read the just-committed file content */
    char *content = NULL; size_t clen = 0;
    if (ss_text_read_file(storage_root, filename, &content, &clen) != 0 || !content) {
        log_error("REPL_PUSH", "failed to read file for replication");
        return;
    }

    /* Build a PUSH_FILE protocol message */
    ProtocolMessage push;
    memset(&push, 0, sizeof(push));
    push.type   = MSG_REQUEST;
    push.sender = ROLE_STORAGE_SERVER;
    push.target = ROLE_STORAGE_SERVER;
    /* Truncate content to fit in payload — MAX_PAYLOAD_SIZE chars */
    if (clen >= (size_t)(MAX_PAYLOAD_SIZE - 256)) {
        clen = MAX_PAYLOAD_SIZE - 257;
        content[clen] = '\0';
    }
    push.payload_length = snprintf(push.payload, sizeof(push.payload),
                                   "cmd=PUSH_FILE;filename=%s;content=%s",
                                   filename, content);
    free(content);
    if (push.payload_length < 0 || push.payload_length >= (int)sizeof(push.payload)) {
        log_error("REPL_PUSH", "payload truncated, skipping replication");
        return;
    }

    /* Open TCP connection to replica NM port */
    char port_s[16];
    snprintf(port_s, sizeof(port_s), "%d", replica_nm_port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(replica_ip, port_s, &hints, &res) != 0 || !res) {
        log_error("REPL_PUSH", "getaddrinfo failed for replica");
        return;
    }
    int sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock < 0) { freeaddrinfo(res); log_error("REPL_PUSH", "socket failed"); return; }

    /* 2-second connect timeout */
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (connect(sock, res->ai_addr, res->ai_addrlen) != 0) {
        freeaddrinfo(res);
        close(sock);
        log_error("REPL_PUSH", "connect to replica failed");
        return;
    }
    freeaddrinfo(res);

    /* Serialize and send */
    char line[MAX_MSG_SIZE];
    serialize_message(&push, line);
    size_t llen = strlen(line);
    size_t sent = 0;
    while (sent < llen) {
        ssize_t w = write(sock, line + sent, llen - sent);
        if (w <= 0) { close(sock); log_error("REPL_PUSH", "send failed"); return; }
        sent += (size_t)w;
    }
    /* Write newline delimiter */
    write(sock, "\n", 1);

    /* Read reply (ignore content, just drain) */
    char resp[MAX_MSG_SIZE];
    memset(resp, 0, sizeof(resp));
    read(sock, resp, sizeof(resp) - 1);
    close(sock);

    char dbg[128];
    snprintf(dbg, sizeof(dbg), "replicated file=%s to %s:%d", filename, replica_ip, replica_nm_port);
    log_info("REPL_PUSH", dbg);
}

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
    (void)root; (void)filename; (void)user; (void)write; (void)s;
    /* Access control enforced by name server; storage always allows. */
    return 0;
}

static int append_empty_sentence(SSTextDoc *doc) {
    SSSentence ns; memset(&ns, 0, sizeof(ns));
    SSSentence *arr = (SSSentence*)realloc(doc->sentences, sizeof(SSSentence) * (doc->count + 1));
    if (!arr) return -1;
    doc->sentences = arr;
    doc->sentences[doc->count] = ns;
    doc->count += 1;
    return 0;
}

static int send_sentence_line(ss_sock_t s, const SSSentence *sen) {
    char *line = NULL;
    size_t len = 0;
    if (ss_sentence_to_string(sen, &line, &len) != 0) {
        ss_send_line(s, "ERROR: IO_ERROR");
        return -1;
    }
    if (len == 0) {
        (void)ss_send_line(s, "");
    } else {
        (void)ss_send_line(s, line);
    }
    free(line);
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
        if (send_sentence_line(s, sen) != 0) {
            ss_text_free(&doc);
            ss_net_close(s);
            return -1;
        }
        struct timespec delay = { .tv_sec = 0, .tv_nsec = 100000000L };
        nanosleep(&delay, NULL);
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

    format_size(st.st_size, size_str, sizeof(size_str));
    snprintf(line, sizeof(line), "=== File Information: %s ===", filename);
    ss_send_line(s, line);

    SSMeta meta; memset(&meta, 0, sizeof(meta));
    if (ss_meta_load(root, filename, &meta) != 0) {
        snprintf(meta.owner, sizeof(meta.owner), "unknown");
    }
    const char *owner_name = meta.owner[0] ? meta.owner : "unknown";
    format_epoch(meta.created_at, created_buf, sizeof(created_buf));
    format_epoch(meta.updated_at, updated_buf, sizeof(updated_buf));

    long long char_count = (long long)st.st_size;
    size_t words = 0;
    char *data = NULL; size_t data_len = 0;
    if (ss_text_read_file(root, filename, &data, &data_len) == 0 && data) {
        words = count_words_buffer(data, data_len);
    }
    if (data) free(data);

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
            if (append_empty_sentence(&doc) != 0) {
                ss_send_line(s, "ERROR: NO_MEMORY");
                ss_text_free(&doc);
                ss_net_close(s);
                return NULL;
            }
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
                if (rf != 0) {
                    old = (char*)calloc(1, 1);
                    old_len = 0;
                }
                if (old) {
                    int pr = ss_history_push(filename, old, old_len);
                    {
                        char d[128]; snprintf(d, sizeof(d), "history_push rc=%d", pr);
                        log_info("DEBUG_COMMIT", d);
                    }
                    free(old);
                }
                log_info("DEBUG_CLIENT", "starting commit");
                ss_text_trim_trailing_empty(&doc);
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
                    /* feat: replicate to replica SS (best-effort, async-safe) */
                    SSMeta repl_meta;
                    if (ss_meta_load(storage_root, filename, &repl_meta) == 0 &&
                        repl_meta.replica_ip[0] && repl_meta.replica_nm_port > 0) {
                        log_info("REPL_PUSH", "triggering replication after commit");
                        ss_replicate_to(storage_root, filename,
                                        repl_meta.replica_ip, repl_meta.replica_nm_port);
                    }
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

                // Bounds: allow 1 .. count+1 (idx==count+1 means append at end)
                if (idx > sen->count + 1) {
                    idx = sen->count + 1;
                }

                // Compute insertion position (0-based) using BEFORE semantics with 1-based indices:
                // idx in [1..count] => insert before that word (pos0=idx-1)
                // idx==count+1 => append at end (pos0=count)
                int pos0 = 0;
                if (idx <= sen->count) pos0 = idx - 1;
                else /* idx == sen->count + 1 */ pos0 = sen->count;

                int cur_sentence = sentence_no;
                int insert_pos = pos0;
                const char *cursor = content;
                while (*cursor) {
                    while (*cursor == ' ') cursor++;
                    if (!*cursor) break;

                    const char *pdelim = strpbrk(cursor, ".!?");
                    const char *chunk_end = pdelim ? pdelim : cursor + strlen(cursor);
                    size_t chunk_len = (size_t)(chunk_end - cursor);
                    while (chunk_len > 0 && isspace((unsigned char)cursor[chunk_len - 1])) chunk_len--;

                    if (chunk_len > 0) {
                        int before = doc.sentences[cur_sentence].count;
                        int ar = ss_text_apply_n(&doc, cur_sentence, insert_pos, cursor, chunk_len);
                        if (ar != 0) {
                            ss_lock_release_all(owner);
                            ss_text_free(&doc);
                            ss_net_close(s);
                            return NULL;
                        }
                        SSSentence *cs = &doc.sentences[cur_sentence];
                        int after = cs->count;
                        insert_pos += (after - before);
                    }

                    if (!pdelim) break;

                    int end_sentence = cur_sentence;
                    SSSentence *cs2 = &doc.sentences[cur_sentence];
                    if (cs2->delim != 0) {
                        end_sentence = cur_sentence + 1;
                    }
                    if (end_sentence >= doc.count) {
                        if (append_empty_sentence(&doc) != 0) {
                            ss_lock_release_all(owner);
                            ss_text_free(&doc);
                            ss_send_line(s, "ERROR: NO_MEMORY");
                            ss_net_close(s);
                            return NULL;
                        }
                    }
                    SSSentence *ds = &doc.sentences[end_sentence];
                    ds->delim = *pdelim;

                    int next_sentence = end_sentence + 1;
                    if (next_sentence >= doc.count) {
                        if (append_empty_sentence(&doc) != 0) {
                            ss_lock_release_all(owner);
                            ss_text_free(&doc);
                            ss_send_line(s, "ERROR: NO_MEMORY");
                            ss_net_close(s);
                            return NULL;
                        }
                    }
                    cur_sentence = next_sentence;
                    insert_pos = 0;
                    cursor = pdelim + 1;
                }
                if (strcmp(line, "")) { /* avoid logging blank */ }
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


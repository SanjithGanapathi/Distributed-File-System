#define _POSIX_C_SOURCE 200112L
#include "ss_control.h"
#include "ss_net.h"
#include "ss_text.h"
#include "ss_meta.h"
#include "protocol_common.h"
#include "log_common.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <dirent.h>
#include <time.h>
#include <pwd.h>
#include <grp.h>
#include <stdarg.h>

static int build_path(char *out, size_t cap, const char *root, const char *name) {
    if (!out || cap == 0 || !root || !name) return -1;
    // simple validation: reject slashes and parent refs
    for (const char *p = name; *p; ++p) {
        if (*p == '/' || *p == '\\') return -1;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return -1;
    int n = snprintf(out, cap, "%s/%s", root, name);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static void respond_type(ss_sock_t s, MessageType type, const char *payload) {
    ProtocolMessage resp; memset(&resp, 0, sizeof(resp));
    resp.sender = ROLE_STORAGE_SERVER;
    resp.target = ROLE_NAME_SERVER;
    resp.type = type;
    if (payload && payload[0]) {
        strncpy(resp.payload, payload, sizeof(resp.payload)-1);
    } else {
        resp.payload[0] = '\0';
    }
    resp.payload_length = (int)strlen(resp.payload);
    char line[MAX_MSG_SIZE]; serialize_message(&resp, line);
    (void)ss_send_line(s, line);
}
static const char* kv_get(const char *payload, const char *key, char *buf, size_t cap) {
    if (!payload || !key || !buf || cap == 0) return NULL;
    // make a copy to tokenize (thread-safe)
    size_t L = strlen(payload);
    if (L >= 4096) return NULL;
    char tmp[4096];
    memcpy(tmp, payload, L + 1);

    char *save = NULL;
    char *tok = strtok_r(tmp, ";", &save);
    while (tok) {
        char *p = tok;
        while (*p && isspace((unsigned char)*p)) p++;
        char *eq = strchr(p, '=');
        if (eq) {
            char *k_end = eq - 1;
            while (k_end >= p && isspace((unsigned char)*k_end)) k_end--;
            size_t t_klen = (size_t)((k_end >= p) ? (k_end - p + 1) : 0);
            if (t_klen == strlen(key)) {
                int match = 1;
                for (size_t i = 0; i < t_klen; ++i) {
                    unsigned char ca = (unsigned char)tolower((unsigned char)p[i]);
                    unsigned char cb = (unsigned char)tolower((unsigned char)key[i]);
                    if (ca != cb) { match = 0; break; }
                }
                if (match) {
                    char *v = eq + 1;
                    while (*v && isspace((unsigned char)*v)) v++;
                    strncpy(buf, v, cap - 1);
                    buf[cap - 1] = '\0';
                    size_t blen = strlen(buf);
                    while (blen > 0 && isspace((unsigned char)buf[blen - 1])) { buf[--blen] = '\0'; }
                    return buf;
                }
            }
        }
        tok = strtok_r(NULL, ";", &save);
    }
    return NULL;
}

static int handle_create(const char *storage_root, const char *filename, const char *owner) {
    char path[PATH_MAX];
    if (build_path(path, sizeof(path), storage_root, filename) != 0) {
        return -2; // invalid name/path
    }
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0) {
        if (errno == EEXIST) return -3; // already exists
        return -1; // generic IO error
    }
    close(fd);
    // initialize metadata file if missing (owner unknown by default)
    (void)ss_meta_init_if_missing(storage_root, filename, owner);
    return 0;
}

static int handle_delete(const char *storage_root, const char *filename) {
    char path[PATH_MAX];
    if (build_path(path, sizeof(path), storage_root, filename) != 0) {
        return -2; // invalid name/path
    }
    if (unlink(path) != 0) {
        if (errno == ENOENT) return -4; // not found
        return -1;
    }
    (void)ss_meta_delete(storage_root, filename);
    return 0;
}

static void respond(ss_sock_t s, int ok, const char *err_code, const char *msg) {
    log_info("DEBUG_RESPOND", "respond called");
    ProtocolMessage resp; memset(&resp, 0, sizeof(resp));
    resp.sender = ROLE_STORAGE_SERVER;
    resp.target = ROLE_NAME_SERVER;
    if (ok == 0) {
        resp.type = MSG_ACK;
        if (msg && msg[0]) {
            strncpy(resp.payload, msg, sizeof(resp.payload)-1);
        } else {
            strncpy(resp.payload, "OK", sizeof(resp.payload)-1);
        }
    } else {
        resp.type = MSG_ERROR;
        if (err_code && msg) {
            snprintf(resp.payload, sizeof(resp.payload), "%s:%s", err_code, msg);
        } else if (err_code) {
            strncpy(resp.payload, err_code, sizeof(resp.payload)-1);
        } else {
            strncpy(resp.payload, "ERROR", sizeof(resp.payload)-1);
        }
    }
    resp.payload_length = (int)strlen(resp.payload);
    log_info("DEBUG_RESPOND", "serializing message");
    char line[MAX_MSG_SIZE]; serialize_message(&resp, line);
    log_info("DEBUG_RESPOND", "sending line");
    int send_rc = ss_send_line(s, line);
    log_info("DEBUG_RESPOND", send_rc == 0 ? "send OK" : "send FAILED");
}

static void appendf_dyn(char **out, size_t *olen, size_t *ocap, const char *fmt, ...) {
    if (!out || !olen || !ocap || !fmt) return;
    va_list ap;
    va_start(ap, fmt);
    char tmp[1024];
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return;
    size_t need = (size_t)n;
    if (*olen + need + 1 > *ocap) {
        size_t nc = *ocap ? (*ocap * 2) : 4096;
        while (nc < *olen + need + 1) nc *= 2;
        char *nb = (char*)realloc(*out, nc);
        if (!nb) return;
        *out = nb; *ocap = nc;
    }
    memcpy((*out) + (*olen), tmp, need);
    *olen += need;
    (*out)[*olen] = '\0';
}

static int dispatch_request(const char *storage_root, ss_sock_t s, const ProtocolMessage *req) {
    char cmd[64] = "";
    char filename[256] = "";
    char actor[64] = "";

    if (!kv_get(req->payload, "cmd", cmd, sizeof(cmd))) {
        log_error("CTRL_PARSE", "missing cmd");
        respond(s, -1, "BAD_REQUEST", "missing cmd");
        return -1;
    }

    (void)kv_get(req->payload, "user", actor, sizeof(actor));
    if (!actor[0]) snprintf(actor, sizeof(actor), "unknown");

    if (strcmp(cmd, "CREATE") == 0) {
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char details[512]; snprintf(details, sizeof(details), "CREATE file=%s", filename);
        log_info("CTRL_REQ", details);
        int rc = handle_create(storage_root, filename, actor);
        if (rc == 0) {
            log_info("CTRL_DONE", details);
            log_info("DEBUG_CREATE", "before respond");
            respond(s, 0, NULL, NULL);
            log_info("DEBUG_CREATE", "after respond");
            return 0;
        }
        if (rc == -2) { respond(s, -1, "INVALID_NAME", filename); return -1; }
        if (rc == -3) { respond(s, -1, "FILE_EXISTS", filename); return -1; }
        respond(s, -1, "IO_ERROR", filename);
        return -1;
    } else if (strcmp(cmd, "DELETE") == 0) {
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char details[512]; snprintf(details, sizeof(details), "DELETE file=%s", filename);
        log_info("CTRL_REQ", details);
        SSMeta meta; ss_meta_load(storage_root, filename, &meta);
        if (!ss_meta_user_can_write(&meta, actor)) {
            respond(s, -1, "PERMISSION_DENIED", filename);
            return -1;
        }
        int rc = handle_delete(storage_root, filename);
        if (rc == 0) {
            log_info("CTRL_DONE", details);
            respond(s, 0, NULL, NULL);
            return 0;
        }
        if (rc == -2) { respond(s, -1, "INVALID_NAME", filename); return -1; }
        if (rc == -4) { respond(s, -1, "FILE_NOT_FOUND", filename); return -1; }
        respond(s, -1, "IO_ERROR", filename);
        return -1;
    } else if (strcmp(cmd, "ACLUPDATE") == 0) {
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char user[128] = "";
        if (!kv_get(req->payload, "user", user, sizeof(user))) {
            respond(s, -1, "BAD_REQUEST", "missing user");
            return -1;
        }
        char perm_s[16] = "0";
        kv_get(req->payload, "perm", perm_s, sizeof(perm_s));
        int perm = atoi(perm_s);
        if (perm <= 0) perm = 1;
        if (perm > 2) perm = 2;
        int rc = ss_meta_store_permission(storage_root, filename, user, perm);
        if (rc == 0) {
            respond(s, 0, NULL, NULL);
            return 0;
        }
        respond(s, -1, "ACL_UPDATE_FAILED", filename);
        return -1;
    } else if (strcmp(cmd, "ACLREMOVE") == 0) {
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char user[128] = "";
        if (!kv_get(req->payload, "user", user, sizeof(user))) {
            respond(s, -1, "BAD_REQUEST", "missing user");
            return -1;
        }
        int rc = ss_meta_remove_permission(storage_root, filename, user);
        if (rc == 0) {
            respond(s, 0, NULL, NULL);
            return 0;
        }
        respond(s, -1, "ACL_REMOVE_FAILED", filename);
        return -1;
    } else if (strcmp(cmd, "VIEW") == 0 || strcmp(cmd, "INFO_BATCH") == 0) {
        char all_s[8] = "0"; char long_s[8] = "0"; char count_s[16] = "0";
        int view_all = 0, view_long = 0, count = 0;
        (void)kv_get(req->payload, "all", all_s, sizeof(all_s));
        (void)kv_get(req->payload, "long", long_s, sizeof(long_s));
        (void)kv_get(req->payload, "count", count_s, sizeof(count_s));
        view_all = (all_s[0] == '1');
        view_long = (long_s[0] == '1');
        count = atoi(count_s);

        char *out = NULL; size_t olen = 0, ocap = 0;
        appendf_dyn(&out, &olen, &ocap, "status=ok\n");

        if (view_all) {
            DIR *d = opendir(storage_root);
            if (!d) { free(out); respond(s, -1, "IO_ERROR", "opendir"); return -1; }
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                char path[PATH_MAX];
                if (build_path(path, sizeof(path), storage_root, de->d_name) != 0) continue;
                struct stat st; if (stat(path, &st) != 0) continue;
                if (!S_ISREG(st.st_mode)) continue;
                if (!view_long) {
                    appendf_dyn(&out, &olen, &ocap, "%s\n", de->d_name);
                } else {
                    char *data = NULL; size_t len = 0;
                    int rf = ss_text_read_file(storage_root, de->d_name, &data, &len);
                    size_t words = 0; if (rf == 0 && data) {
                        int inw = 0; for (size_t i = 0; i < len; ++i) {
                            if (isspace((unsigned char)data[i])) { if (inw) inw = 0; }
                            else { if (!inw) { words++; inw = 1; } }
                        }
                    }
                    if (data) free(data);
                    char timebuf[64]; struct tm *mt = localtime(&st.st_mtime);
                    if (mt) strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", mt); else strncpy(timebuf, "-", sizeof(timebuf));
                    struct passwd *pw = getpwuid(st.st_uid);
                    SSMeta meta; int mrc = ss_meta_load(storage_root, de->d_name, &meta);
                    char owner[64]; snprintf(owner, sizeof(owner), "%s", (mrc == 0 && meta.owner[0]) ? meta.owner : (pw ? pw->pw_name : "unknown"));
                    appendf_dyn(&out, &olen, &ocap, "%s size=%lld chars=%lld words=%zu mtime=%s owner=%s perm=%04o\n",
                                de->d_name, (long long)st.st_size, (long long)st.st_size, words, timebuf, owner, st.st_mode & 0777);
                }
            }
            closedir(d);
        } else if (count > 0) {
            for (int i = 0; i < count; ++i) {
                char key[32]; snprintf(key, sizeof(key), "file%d", i);
                char name[256] = ""; if (!kv_get(req->payload, key, name, sizeof(name))) continue;
                char path[PATH_MAX]; if (build_path(path, sizeof(path), storage_root, name) != 0) continue;
                struct stat st; if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
                if (!view_long) {
                    appendf_dyn(&out, &olen, &ocap, "%s\n", name);
                } else {
                    char *data = NULL; size_t len = 0; size_t words = 0;
                    int rf = ss_text_read_file(storage_root, name, &data, &len);
                    if (rf == 0 && data) {
                        int inw = 0; for (size_t i = 0; i < len; ++i) {
                            if (isspace((unsigned char)data[i])) { if (inw) inw = 0; }
                            else { if (!inw) { words++; inw = 1; } }
                        }
                    }
                    if (data) free(data);
                    char timebuf[64]; struct tm *mt = localtime(&st.st_mtime);
                    if (mt) strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", mt); else strncpy(timebuf, "-", sizeof(timebuf));
                    struct passwd *pw = getpwuid(st.st_uid);
                    SSMeta meta; int mrc = ss_meta_load(storage_root, name, &meta);
                    char owner[64]; snprintf(owner, sizeof(owner), "%s", (mrc == 0 && meta.owner[0]) ? meta.owner : (pw ? pw->pw_name : "unknown"));
                    appendf_dyn(&out, &olen, &ocap, "%s size=%lld chars=%lld words=%zu mtime=%s owner=%s perm=%04o\n",
                                name, (long long)st.st_size, (long long)st.st_size, words, timebuf, owner, st.st_mode & 0777);
                }
            }
        } else {
            free(out);
            respond(s, -1, "BAD_REQUEST", "missing list and all=0");
            return -1;
        }

        if (!out) {
            respond(s, 0, NULL, "status=ok\n");
            return 0;
        }
        if (olen >= MAX_PAYLOAD_SIZE) olen = MAX_PAYLOAD_SIZE - 1;
        out[olen] = '\0';
        respond(s, 0, NULL, out);
        free(out);
        return 0;
    } else if (strcmp(cmd, "VIEW_INFO") == 0) {
        // NM -> SS stats query: cmd=VIEW_INFO;count=M;files=f1,f2,... (M<=5)
        char count_s[16] = "0"; (void)kv_get(req->payload, "count", count_s, sizeof(count_s));
        int count = atoi(count_s);
        char files_csv[2048] = ""; (void)kv_get(req->payload, "files", files_csv, sizeof(files_csv));

        // Prepare response buffer
        char *out = NULL; size_t olen = 0, ocap = 0;
        appendf_dyn(&out, &olen, &ocap, "cmd=VIEW_INFO");

        // Collect items
        char items_buf[1] = {0}; // placeholder
        appendf_dyn(&out, &olen, &ocap, ";count=%d;items=", count);

        int emitted = 0;
        if (files_csv[0]) {
            char csv_copy[2048]; strncpy(csv_copy, files_csv, sizeof(csv_copy)-1); csv_copy[sizeof(csv_copy)-1] = '\0';
            char *save = NULL; char *name = strtok_r(csv_copy, ",", &save);
            while (name) {
                // Trim spaces
                while (*name == ' ' || *name == '\t') name++;
                char path[PATH_MAX];
                if (build_path(path, sizeof(path), storage_root, name) == 0) {
                    struct stat st; int have = (stat(path, &st) == 0 && S_ISREG(st.st_mode));
                    long long chars = 0; long long words = 0; long long at = 0;
                    if (have) {
                        chars = (long long)st.st_size;
                        at = (long long)st.st_atime;
                        char *data = NULL; size_t len = 0;
                        if (ss_text_read_file(storage_root, name, &data, &len) == 0 && data) {
                            int inw = 0; for (size_t i = 0; i < len; ++i) {
                                if (isspace((unsigned char)data[i])) { if (inw) inw = 0; }
                                else { if (!inw) { words++; inw = 1; } }
                            }
                        }
                        if (data) free(data);
                    }
                    // Append separator if needed
                    if (emitted > 0) appendf_dyn(&out, &olen, &ocap, "|");
                    appendf_dyn(&out, &olen, &ocap, "filename=%s,words=%lld,chars=%lld,last_access=%lld",
                                name, words, chars, at);
                    emitted++;
                }
                name = strtok_r(NULL, ",", &save);
            }
        }

        if (olen >= MAX_PAYLOAD_SIZE) olen = MAX_PAYLOAD_SIZE - 1; // safety
        if (out) out[olen] = '\0';
        respond_type(s, MSG_RESPONSE, out ? out : "cmd=VIEW_INFO;count=0;items=");
        free(out);
        return 0;
    } else if (strcmp(cmd, "PING") == 0) {
        /* feat: heartbeat ping — reply PONG so NM knows we're alive */
        respond(s, 0, NULL, "PONG");
        return 0;

    } else if (strcmp(cmd, "SET_REPLICA") == 0) {
        /* feat: NM tells this SS where its replica lives.
         * Persisted in .meta so it survives restarts. */
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char rep_ip[64] = "";
        char rep_port_s[16] = "0";
        kv_get(req->payload, "replica_ip", rep_ip, sizeof(rep_ip));
        kv_get(req->payload, "replica_nm_port", rep_port_s, sizeof(rep_port_s));
        int rep_port = atoi(rep_port_s);

        SSMeta meta;
        ss_meta_load(storage_root, filename, &meta);
        snprintf(meta.replica_ip, sizeof(meta.replica_ip), "%s", rep_ip);
        meta.replica_nm_port = rep_port;
        int rc = ss_meta_save(storage_root, filename, &meta);
        if (rc != 0) {
            respond(s, -1, "IO_ERROR", "failed to save replica config");
            return -1;
        }
        char detail[128];
        snprintf(detail, sizeof(detail),
                 "SET_REPLICA ok file=%s replica=%s:%d", filename, rep_ip, rep_port);
        log_info("CTRL_REPLICA", detail);
        respond(s, 0, NULL, "OK");
        return 0;

    } else if (strcmp(cmd, "PUSH_FILE") == 0) {
        /* feat: primary SS pushes file content here (we are the replica).
         * Expects payload: cmd=PUSH_FILE;filename=<f>;content=<raw text> */
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        /* content is everything after "content=" key */
        char content_buf[MAX_PAYLOAD_SIZE];
        content_buf[0] = '\0';
        kv_get(req->payload, "content", content_buf, sizeof(content_buf));

        char path[PATH_MAX];
        if (build_path(path, sizeof(path), storage_root, filename) != 0) {
            respond(s, -1, "INVALID_NAME", filename);
            return -1;
        }

        /* Atomic write via tmp+rename — same pattern as ss_text_commit */
        char tmp_path[PATH_MAX];
        int np = snprintf(tmp_path, sizeof(tmp_path), "%s.replpush", path);
        if (np < 0 || (size_t)np >= sizeof(tmp_path)) {
            respond(s, -1, "IO_ERROR", "path too long");
            return -1;
        }
        size_t clen = strlen(content_buf);
        int fd = open(tmp_path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
        if (fd < 0) { respond(s, -1, "IO_ERROR", "open tmp"); return -1; }
        size_t off = 0;
        while (off < clen) {
            ssize_t w = write(fd, content_buf + off, clen - off);
            if (w <= 0) { close(fd); unlink(tmp_path); respond(s, -1, "IO_ERROR", "write"); return -1; }
            off += (size_t)w;
        }
        fsync(fd);
        close(fd);
        if (rename(tmp_path, path) != 0) {
            unlink(tmp_path);
            respond(s, -1, "IO_ERROR", "rename");
            return -1;
        }
        /* Ensure .meta exists for the replica copy */
        (void)ss_meta_init_if_missing(storage_root, filename, "replica");

        char detail2[128];
        snprintf(detail2, sizeof(detail2),
                 "PUSH_FILE ok file=%s bytes=%zu", filename, clen);
        log_info("CTRL_PUSH", detail2);
        respond(s, 0, NULL, "OK");
        return 0;

    } else {
        respond(s, -1, "UNKNOWN_CMD", cmd);
        return -1;
    }
}

int ss_control_server_run(uint16_t nm_port, const char *storage_root) {
    ss_sock_t ls;
    if (ss_tcp_listen(nm_port, 16, &ls) != 0) {
        log_error("CTRL_LISTEN", "failed to bind/listen");
        return -1;
    }
    char msg[128]; snprintf(msg, sizeof(msg), "listening nm_port=%u", (unsigned)nm_port);
    log_info("CTRL_READY", msg);

    for (;;) {
        log_info("DEBUG_CTRL", "loop iteration start");
        ss_sock_t s; char ip[64] = {0}; uint16_t port = 0;
        if (ss_tcp_accept(ls, &s, ip, sizeof(ip), &port) != 0) {
            log_error("CTRL_ACCEPT", "accept failed");
            continue;
        }
        char peer[128]; snprintf(peer, sizeof(peer), "peer=%s:%u", ip, (unsigned)port);
        log_info("CTRL_CONN", peer);

        char line[MAX_MSG_SIZE];
        int r = ss_recv_line(s, line, sizeof(line));
        if (r <= 0) {
            log_error("CTRL_RECV", "empty/failed");
            ss_net_close(s);
            continue;
        }
        ProtocolMessage req; memset(&req, 0, sizeof(req));
        if (deserialize_message(line, &req) != 0) {
            log_error("CTRL_PARSE", "bad frame");
            respond(s, -1, "BAD_FRAME", "parse");
            ss_net_close(s);
            continue;
        }
        if (req.type != MSG_REQUEST) {
            respond(s, -1, "BAD_TYPE", "expect REQUEST");
            ss_net_close(s);
            continue;
        }
        log_info("DEBUG_CTRL", "before dispatch");
        dispatch_request(storage_root, s, &req);
        log_info("DEBUG_CTRL", "after dispatch, before close");
        ss_net_close(s);
        log_info("DEBUG_CTRL", "after close socket");
    }

    // never reached
    // ss_net_close(ls);
    // return 0;
}

#define _POSIX_C_SOURCE 200112L
#include "ss_control.h"
#include "ss_net.h"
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

static int handle_create(const char *storage_root, const char *filename) {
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
    return 0;
}

static void respond(ss_sock_t s, int ok, const char *err_code, const char *msg) {
    log_info("DEBUG_RESPOND", "respond called");
    ProtocolMessage resp; memset(&resp, 0, sizeof(resp));
    resp.sender = ROLE_STORAGE_SERVER;
    resp.target = ROLE_NAME_SERVER;
    if (ok == 0) {
        resp.type = MSG_ACK;
        strncpy(resp.payload, "OK", sizeof(resp.payload)-1);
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

static int dispatch_request(const char *storage_root, ss_sock_t s, const ProtocolMessage *req) {
    char cmd[64] = "";
    char filename[256] = "";

    if (!kv_get(req->payload, "cmd", cmd, sizeof(cmd))) {
        log_error("CTRL_PARSE", "missing cmd");
        respond(s, -1, "BAD_REQUEST", "missing cmd");
        return -1;
    }

    if (strcmp(cmd, "CREATE") == 0) {
        if (!kv_get(req->payload, "filename", filename, sizeof(filename))) {
            respond(s, -1, "BAD_REQUEST", "missing filename");
            return -1;
        }
        char details[512]; snprintf(details, sizeof(details), "CREATE file=%s", filename);
        log_info("CTRL_REQ", details);
        int rc = handle_create(storage_root, filename);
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

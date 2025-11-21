#include "client_handlers.h"
#include "client_nm.h"
#include "client_context.h"
#include "client_log.h"
#include "client_net.h"
#include "protocol_common.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

static const char* kv_get_val(const char *payload, const char *key, char *buf, size_t cap) {
    if (!payload || !key || !buf || cap == 0) return NULL;
    size_t klen = strlen(key);
    const char *p = payload;
    while (p && *p) {
        const char *sep = strchr(p, ';');
        size_t seglen = sep ? (size_t)(sep - p) : strlen(p);
        if (seglen >= klen + 1) {
            if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
                size_t vlen = seglen - (klen + 1);
                if (vlen >= cap) vlen = cap - 1;
                memcpy(buf, p + klen + 1, vlen);
                buf[vlen] = '\0';
                return buf;
            }
        }
        p = sep ? (sep + 1) : NULL;
    }
    return NULL;
}

static void trim_line(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r')) { s[--n] = '\0'; }
}

static int send_user_handshake(sock_t ss) {
    const char *user = client_get_username();
    if (!user || !*user) return 0;
    char line[256];
    snprintf(line, sizeof(line), "USER %s", user);
    if (send_line(ss, line) != 0) return -1;
    char ack[512];
    int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) return -1;
    if (strcmp(ack, "OK") != 0) return -1;
    return 0;
}

static int start_read_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) return -1;
    if (send_user_handshake(ss) != 0) { net_close(ss); return -1; }
    char line[1024];
    snprintf(line, sizeof(line), "READ %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") != 0) { printf("ERROR: %s\n", ack); net_close(ss); return 1; }
    char *acc = NULL; size_t acc_len = 0, acc_cap = 0;
    for (;;) {
        int rr = recv_line(ss, line, sizeof(line));
        if (rr < 0) { free(acc); net_close(ss); return -1; }
        if (strcmp(line, "DONE") == 0) break;
        size_t L = strlen(line);
        if (acc_len + L + 1 > acc_cap) {
            size_t nc = acc_cap ? acc_cap * 2 : 2048;
            while (nc < acc_len + L + 1) nc *= 2;
            char *nb = (char*)realloc(acc, nc);
            if (!nb) { free(acc); net_close(ss); return -1; }
            acc = nb; acc_cap = nc;
        }
        memcpy(acc + acc_len, line, L); acc_len += L; acc[acc_len] = '\0';
    }
    if (acc) {
        if (*acc) printf("%s\n", acc);
        else printf("\n");
        free(acc);
    } else {
        printf("\n");
    }
    net_close(ss);
    return 0;
}

static int start_stream_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) return -1;
    if (send_user_handshake(ss) != 0) { net_close(ss); return -1; }
    char line[1024];
    snprintf(line, sizeof(line), "STREAM %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") != 0) { printf("ERROR: %s\n", ack); net_close(ss); return 1; }
    for (;;) {
        int rr = recv_line(ss, line, sizeof(line));
        if (rr <= 0) { net_close(ss); return -1; }
        if (strcmp(line, "DONE") == 0) break;
        printf("%s ", line); fflush(stdout);
    }
    printf("\n");
    net_close(ss);
    return 0;
}

static int start_write_session(const char *ss_ip, uint16_t ss_port, const char *filename, int sentence_number) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) return -1;
    if (send_user_handshake(ss) != 0) { net_close(ss); return -1; }
    char line[1024];
    snprintf(line, sizeof(line), "WRITE %s %d", filename, sentence_number);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") != 0) { printf("ERROR: %s\n", ack); net_close(ss); return 1; }
    char input[2048];
    for (;;) {
        printf("write> ");
        if (!fgets(input, sizeof(input), stdin)) { net_close(ss); return -1; }
        trim_line(input);
        if (input[0] == '\0') continue;
        if (strcmp(input, "ETIRW") == 0) {
            if (send_line(ss, "ETIRW") != 0) { net_close(ss); return -1; }
            char done[1024]; int rr = recv_line(ss, done, sizeof(done));
            if (rr <= 0) { net_close(ss); return -1; }
            if (strcmp(done, "OK") == 0) { printf("OK\n"); net_close(ss); return 0; }
            printf("ERROR: %s\n", done); net_close(ss); return 1;
        }
        if (send_line(ss, input) != 0) { net_close(ss); return -1; }
    }
}

static int start_undo_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) return -1;
    if (send_user_handshake(ss) != 0) { net_close(ss); return -1; }
    char line[1024];
    snprintf(line, sizeof(line), "UNDO %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") == 0) { printf("OK\n"); net_close(ss); return 0; }
    printf("ERROR: %s\n", ack); net_close(ss); return 1;
}
static int start_info_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) return -1;
    if (send_user_handshake(ss) != 0) { net_close(ss); return -1; }
    char line[2048];
    snprintf(line, sizeof(line), "INFO %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char resp[2048]; int r = recv_line(ss, resp, sizeof(resp));
    if (r <= 0) { net_close(ss); return -1; }
    if (strncmp(resp, "ERROR:", 6) == 0) { printf("%s\n", resp); net_close(ss); return 1; }

    printf("--> File: %s\n", filename ? filename : "");
    for (;;) {
        if (strncmp(resp, "=== File Information:", 22) != 0) {
            printf("--> %s\n", resp);
        }
        r = recv_line(ss, resp, sizeof(resp));
        if (r <= 0) break;
        if (strcmp(resp, "DONE") == 0) break;
    }
    net_close(ss);
    return 0;
}

static int handle_create(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "CREATE", kv, &resp);
    if (rc == 0) { printf("OK\n"); return 0; }
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    return -1;
}
static int handle_exec(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    if (user && user[0]) snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, user);
    else snprintf(kv, sizeof(kv), "filename=%s", cmd->filename);

    ProtocolMessage req; memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST;
    req.sender = ROLE_CLIENT;
    req.target = ROLE_NAME_SERVER;
    snprintf(req.payload, sizeof(req.payload), "cmd=EXEC;%s", kv);
    req.payload_length = (int)strlen(req.payload);

    char out_line[MAX_MSG_SIZE];
    serialize_message(&req, out_line);
    if (send_line(sock, out_line) != 0) return -1;

    for (;;) {
        char in_line[MAX_MSG_SIZE];
        int r = recv_line(sock, in_line, sizeof(in_line));
        if (r <= 0) return -1;

        ProtocolMessage msg; memset(&msg, 0, sizeof(msg));
        if (deserialize_message(in_line, &msg) != 0) return -1;

        if (msg.type == MSG_ERROR) {
            printf("ERROR: %s\n", msg.payload);
            return 1;
        }

        if (msg.type == MSG_DATA || msg.type == MSG_RESPONSE) {
            if (msg.payload[0]) printf("%s\n", msg.payload);
            else printf("\n");
            continue;
        }

        if (msg.type == MSG_ACK) {
            if (strstr(msg.payload, "cmd=EXEC_STOP")) {
                return 0;
            }
            continue;
        }
    }
}

static int handle_delete(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "DELETE", kv, &resp);
    if (rc == 0) { printf("OK\n"); return 0; }
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    return -1;
}

static int handle_read(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "READ", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) return 1;
    unsigned long p = strtoul(port_s, NULL, 10); if (p == 0 || p > 65535) return 1;
    return start_read_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_stream(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "STREAM", kv, &resp);
    if (rc != 0) rc = nm_send_kv_request(sock, "READ", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) return 1;
    unsigned long p = strtoul(port_s, NULL, 10); if (p == 0 || p > 65535) return 1;
    return start_stream_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_write(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;sentence=%d;user=%s", cmd->filename, cmd->sentence_number, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "WRITE", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) return 1;
    unsigned long p = strtoul(port_s, NULL, 10); if (p == 0 || p > 65535) return 1;
    return start_write_session(ss_ip, (uint16_t)p, cmd->filename, cmd->sentence_number);
}

static int handle_undo(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "UNDO", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) return 1;
    unsigned long p = strtoul(port_s, NULL, 10); if (p == 0 || p > 65535) return 1;
    return start_undo_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_info(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "INFO", kv, &resp);
    if (rc != 0) rc = nm_send_kv_request(sock, "READ", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) return 1;
    unsigned long p = strtoul(port_s, NULL, 10); if (p == 0 || p > 65535) return 1;
    return start_info_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_clear(void) {
#ifdef _WIN32
    system("cls");
#else
    system("clear");
#endif
    return 0;
}

static int handle_list(const ClientCommand *cmd, sock_t sock) {
    (void)cmd;
    const char *user = client_get_username();
    char kv[256];
    if (user && user[0]) snprintf(kv, sizeof(kv), "user=%s", user); else kv[0] = '\0';
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "LIST", kv[0] ? kv : NULL, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) return -1;
    resp.payload[MAX_PAYLOAD_SIZE-1] = '\0';
    if (resp.payload[0]) printf("%s\n", resp.payload); else printf("\n");
    return 0;
}

static int handle_addaccess(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;target=%s;perm=%c;user=%s", cmd->filename, cmd->username, cmd->access_perm, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "ADDACCESS", kv, &resp);
    if (rc == 0) { printf("OK\n"); return 0; }
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    return -1;
}

static int handle_remaccess(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;target=%s;user=%s", cmd->filename, cmd->username, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "REMACCESS", kv, &resp);
    if (rc == 0) { printf("OK\n"); return 0; }
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    return -1;
}
static int handle_exec(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    if (!cmd->filename[0]) return -1;
    char kv[512]; snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));

    ProtocolMessage req; memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST; req.sender = ROLE_CLIENT; req.target = ROLE_NAME_SERVER;
    req.payload_length = snprintf(req.payload, sizeof(req.payload), "cmd=EXEC;%s", kv);
    if (req.payload_length < 0) return -1;
    char out_line[MAX_MSG_SIZE]; serialize_message(&req, out_line);
    if (send_line(sock, out_line) != 0) return -1;

    for (;;) {
        char in_line[MAX_MSG_SIZE]; int r = recv_line(sock, in_line, sizeof(in_line));
        if (r <= 0) return -1;
        ProtocolMessage msg; memset(&msg, 0, sizeof(msg));
        if (deserialize_message(in_line, &msg) != 0) return -1;
        if (msg.type == MSG_ERROR) { printf("ERROR: %s\n", msg.payload); return 1; }
        if (msg.type == MSG_ACK) {
            if (strstr(msg.payload, "cmd=EXEC_STOP")) {
                /* Optional: print exit status if present */
                char *exitp = strstr(msg.payload, "exit=");
                if (exitp) {
                    printf("[exit %s]\n", exitp + 5);
                }
                return 0;
            }
            continue;
        }
        if (msg.type == MSG_DATA || msg.type == MSG_RESPONSE) {
            if (msg.payload[0]) {
                printf("%s\n", msg.payload);
                fflush(stdout);
            }
            continue;
        }
    }
}
static int handle_view(const ClientCommand *cmd, sock_t sock) {
    int all = (cmd->flags & VIEW_FLAG_ALL) ? 1 : 0;
    int vlong = (cmd->flags & VIEW_FLAG_LONG) ? 1 : 0;
    char flags[8] = "";
    if (all && vlong) strcpy(flags, "a,l"); else if (all) strcpy(flags, "a"); else if (vlong) strcpy(flags, "l");
    ProtocolMessage req; memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST; req.sender = ROLE_CLIENT; req.target = ROLE_NAME_SERVER;
    if (flags[0]) snprintf(req.payload, sizeof(req.payload), "cmd=VIEW;flags=%s", flags); else snprintf(req.payload, sizeof(req.payload), "cmd=VIEW");
    req.payload_length = (int)strlen(req.payload);
    char out_line[MAX_MSG_SIZE]; serialize_message(&req, out_line);
    if (send_line(sock, out_line) != 0) return -1;
    for (;;) {
        char in_line[MAX_MSG_SIZE]; int r = recv_line(sock, in_line, sizeof(in_line));
        if (r <= 0) return -1;
        ProtocolMessage msg; memset(&msg, 0, sizeof(msg));
        if (deserialize_message(in_line, &msg) != 0) return -1;
        if (msg.type == MSG_ACK) {
            if (strstr(msg.payload, "cmd=VIEW_STOP")) {
                return 0;
            }
            continue;
        }
        if (msg.type == MSG_ERROR) { printf("ERROR: %s\n", msg.payload); return 1; }
        if (msg.type != MSG_DATA && msg.type != MSG_RESPONSE) continue;
        char mode[16] = ""; char files_buf[MAX_PAYLOAD_SIZE] = ""; char items_buf[MAX_PAYLOAD_SIZE] = "";
        (void)kv_get_val(msg.payload, "mode", mode, sizeof(mode));
        if (strcmp(mode, "list") == 0) {
            if (kv_get_val(msg.payload, "files", files_buf, sizeof(files_buf))) {
                char *saveptr = NULL; char *tok = strtok_r(files_buf, ",", &saveptr);
                while (tok) {
                    if (*tok) printf("--> %s\n", tok);
                    tok = strtok_r(NULL, ",", &saveptr);
                }
            }
            continue;
        }
        if (strcmp(mode, "long") == 0) {
            if (kv_get_val(msg.payload, "items", items_buf, sizeof(items_buf))) {
                char *savei = NULL; char *entry = strtok_r(items_buf, "|", &savei);
                while (entry) {
                    char ebuf[1024]; strncpy(ebuf, entry, sizeof(ebuf)-1); ebuf[sizeof(ebuf)-1] = '\0';
                    char *p = ebuf; char *fname = NULL; long long words = -1, chars = -1, last_access = -1; char owner[128] = "";
                    for (char *seg = strtok(p, ","); seg; seg = strtok(NULL, ",")) {
                        char *eq = strchr(seg, '='); if (!eq) continue; *eq = '\0';
                        const char *k = seg; const char *v = eq + 1;
                        if (strcmp(k, "filename") == 0) fname = (char*)v;
                        else if (strcmp(k, "words") == 0) words = strtoll(v, NULL, 10);
                        else if (strcmp(k, "chars") == 0) chars = strtoll(v, NULL, 10);
                        else if (strcmp(k, "last_access") == 0) last_access = strtoll(v, NULL, 10);
                        else if (strcmp(k, "owner") == 0) { strncpy(owner, v, sizeof(owner)-1); owner[sizeof(owner)-1] = '\0'; }
                    }
                    if (fname) {
                        long long wv = (words >= 0) ? words : 0;
                        long long cv = (chars >= 0) ? chars : 0;
                        char timebuf[32] = "-";
                        if (last_access > 0) {
                            time_t t = (time_t)last_access;
                            struct tm *tmv = localtime(&t);
                            if (tmv) {
                                strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M", tmv);
                            }
                        }
                        const char *owner_disp = owner[0] ? owner : "-";
                        printf("--> %s | words=%lld | chars=%lld | time=%s | owner=%s\n",
                               fname, wv, cv, timebuf, owner_disp);
                    }
                    entry = strtok_r(NULL, "|", &savei);
                }
            }
            continue;
        }
        printf("%s\n", msg.payload);
    }
}

int client_handle_command(const ClientCommand *cmd, sock_t sock) {
    if (!cmd) return -1;
    switch (cmd->type) {
        case CMD_CREATE: return handle_create(cmd, sock);
        case CMD_DELETE: return handle_delete(cmd, sock);
        case CMD_READ: return handle_read(cmd, sock);
        case CMD_WRITE: return handle_write(cmd, sock);
        case CMD_STREAM: return handle_stream(cmd, sock);
        case CMD_VIEW: return handle_view(cmd, sock);
        case CMD_UNDO: return handle_undo(cmd, sock);
        case CMD_INFO: return handle_info(cmd, sock);
        case CMD_CLEAR: return handle_clear();
        case CMD_LIST: return handle_list(cmd, sock);
        case CMD_ADDACCESS: return handle_addaccess(cmd, sock);
        case CMD_REMACCESS: return handle_remaccess(cmd, sock);
        case CMD_EXEC: return handle_exec(cmd, sock);
        case CMD_QUIT:
        case CMD_EMPTY: return 0;
        default: return -1;
    }
}

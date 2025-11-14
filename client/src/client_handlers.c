#include "client_handlers.h"
#include "client_nm.h"
#include "client_context.h"
#include "client_log.h"
#include "client_net.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char* kv_get_val(const char *payload, const char *key, char *buf, size_t cap);
static void trim_line(char *s);
static int start_read_session(const char *ss_ip, uint16_t ss_port, const char *filename);
static int start_stream_session(const char *ss_ip, uint16_t ss_port, const char *filename);
static int start_write_session(const char *ss_ip, uint16_t ss_port, const char *filename, int sentence_number);
static int start_undo_session(const char *ss_ip, uint16_t ss_port, const char *filename);

static int handle_create(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));

    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "CREATE", kv, &resp);
    if (rc == 0) {
        char d[512]; snprintf(d, sizeof(d), "CREATE_OK file=%s", cmd->filename);
        client_log_info("NM_ACK", d);
        printf("OK\n");
        return 0;
    } else if (rc > 0) {
        char d[512]; snprintf(d, sizeof(d), "CREATE_ERR file=%s reason=%s", cmd->filename, resp.payload);
        client_log_error("NM_ERROR", d);
        printf("ERROR: %s\n", resp.payload);
        return 1;
    }
    client_log_error("NM_IO", "CREATE transport/parse error");
    fprintf(stderr, "NM I/O error\n");
    return -1;
}

static int handle_undo(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));

    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "UNDO", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) { client_log_error("NM_IO", "UNDO transport/parse error"); fprintf(stderr, "NM I/O error\n"); return -1; }
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) {
        client_log_error("UNDO", "NM missing ss endpoint");
        printf("ERROR: NM missing ss endpoint\n");
        return 1;
    }
    unsigned long p = strtoul(port_s, NULL, 10);
    if (p == 0 || p > 65535) { printf("ERROR: bad client_port\n"); return 1; }
    return start_undo_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int start_undo_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) {
        client_log_error("UNDO", "connect to SS failed");
        fprintf(stderr, "SS connect failed to %s:%u\n", ss_ip, (unsigned)ss_port);
        return -1;
    }
    char line[1024];
    snprintf(line, sizeof(line), "UNDO %s", filename);
    if (send_line(ss, line) != 0) { client_log_error("UNDO", "send failed"); net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { client_log_error("UNDO", "no ack"); net_close(ss); return -1; }
    if (strcmp(ack, "OK") == 0) {
        printf("OK\n");
        net_close(ss);
        return 0;
    }
    printf("ERROR: %s\n", ack);
    client_log_error("UNDO", ack);
    net_close(ss);
    return 1;
}

static int handle_read(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "READ", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) { client_log_error("NM_IO", "READ transport/parse error"); fprintf(stderr, "NM I/O error\n"); return -1; }
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) {
        client_log_error("READ", "NM missing ss endpoint");
        printf("ERROR: NM missing ss endpoint\n");
        return 1;
    }
    unsigned long p = strtoul(port_s, NULL, 10);
    if (p == 0 || p > 65535) { printf("ERROR: bad client_port\n"); return 1; }
    return start_read_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_stream(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));
    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "STREAM", kv, &resp);
    if (rc > 0) { printf("ERROR: %s\n", resp.payload); return 1; }
    if (rc != 0) { client_log_error("NM_IO", "STREAM transport/parse error"); fprintf(stderr, "NM I/O error\n"); return -1; }
    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) {
        client_log_error("STREAM", "NM missing ss endpoint");
        printf("ERROR: NM missing ss endpoint\n");
        return 1;
    }
    unsigned long p = strtoul(port_s, NULL, 10);
    if (p == 0 || p > 65535) { printf("ERROR: bad client_port\n"); return 1; }
    return start_stream_session(ss_ip, (uint16_t)p, cmd->filename);
}

static int handle_delete(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;user=%s", cmd->filename, (user?user:""));

    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "DELETE", kv, &resp);
    if (rc == 0) {
        char d[512]; snprintf(d, sizeof(d), "DELETE_OK file=%s", cmd->filename);
        client_log_info("NM_ACK", d);
        printf("OK\n");
        return 0;
    } else if (rc > 0) {
        char d[512]; snprintf(d, sizeof(d), "DELETE_ERR file=%s reason=%s", cmd->filename, resp.payload);
        client_log_error("NM_ERROR", d);
        printf("ERROR: %s\n", resp.payload);
        return 1;
    }
    client_log_error("NM_IO", "DELETE transport/parse error");
    fprintf(stderr, "NM I/O error\n");
    return -1;
}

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

static int start_read_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) {
        client_log_error("READ", "connect to SS failed");
        fprintf(stderr, "SS connect failed to %s:%u\n", ss_ip, (unsigned)ss_port);
        return -1;
    }
    char line[1024];
    snprintf(line, sizeof(line), "READ %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") != 0) {
        printf("ERROR: %s\n", ack);
        client_log_error("READ", ack);
        net_close(ss);
        return 1;
    }
    char *acc = NULL; size_t acc_len = 0, acc_cap = 0;
    for (;;) {
        int rr = recv_line(ss, line, sizeof(line));
        if (rr <= 0) { free(acc); net_close(ss); return -1; }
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
        printf("%s\n", acc);
        free(acc);
    } else {
        printf("\n");
    }
    net_close(ss);
    return 0;
}

static int start_stream_session(const char *ss_ip, uint16_t ss_port, const char *filename) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) {
        client_log_error("STREAM", "connect to SS failed");
        fprintf(stderr, "SS connect failed to %s:%u\n", ss_ip, (unsigned)ss_port);
        return -1;
    }
    char line[1024];
    snprintf(line, sizeof(line), "STREAM %s", filename);
    if (send_line(ss, line) != 0) { net_close(ss); return -1; }
    char ack[1024]; int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) { net_close(ss); return -1; }
    if (strcmp(ack, "OK") != 0) {
        printf("ERROR: %s\n", ack);
        client_log_error("STREAM", ack);
        net_close(ss);
        return 1;
    }
    for (;;) {
        int rr = recv_line(ss, line, sizeof(line));
        if (rr <= 0) { net_close(ss); return -1; }
        if (strcmp(line, "DONE") == 0) break;
        printf("%s ", line);
        fflush(stdout);
    }
    printf("\n");
    net_close(ss);
    return 0;
}

static int start_write_session(const char *ss_ip, uint16_t ss_port, const char *filename, int sentence_number) {
    sock_t ss;
    if (tcp_connect(ss_ip, ss_port, &ss) != 0) {
        client_log_error("WRITE", "connect to SS failed");
        fprintf(stderr, "SS connect failed to %s:%u\n", ss_ip, (unsigned)ss_port);
        return -1;
    }

    char line[1024];
    snprintf(line, sizeof(line), "WRITE %s %d", filename, sentence_number);
    if (send_line(ss, line) != 0) {
        client_log_error("WRITE", "send start failed");
        net_close(ss);
        return -1;
    }

    char ack[1024];
    int r = recv_line(ss, ack, sizeof(ack));
    if (r <= 0) {
        client_log_error("WRITE", "no start ack");
        net_close(ss);
        return -1;
    }
    if (strcmp(ack, "OK") != 0) {
        fprintf(stderr, "ERROR: %s\n", ack);
        client_log_error("WRITE", ack);
        net_close(ss);
        return 1;
    }

    char input[2048];
    for (;;) {
        printf("write> ");
        if (!fgets(input, sizeof(input), stdin)) {
            client_log_error("WRITE", "stdin closed");
            net_close(ss);
            return -1;
        }
        trim_line(input);
        if (input[0] == '\0') continue;
        if (strcmp(input, "ETIRW") == 0) {
            if (send_line(ss, "ETIRW") != 0) {
                client_log_error("WRITE", "send ETIRW failed");
                net_close(ss);
                return -1;
            }
            char done[1024];
            int rr = recv_line(ss, done, sizeof(done));
            if (rr <= 0) {
                client_log_error("WRITE", "no commit ack");
                net_close(ss);
                return -1;
            }
            if (strcmp(done, "OK") == 0) {
                client_log_info("WRITE", "commit OK");
                printf("OK\n");
                net_close(ss);
                return 0;
            }
            fprintf(stderr, "ERROR: %s\n", done);
            client_log_error("WRITE", done);
            net_close(ss);
            return 1;
        }
        char *sp = strchr(input, ' ');
        if (!sp || sp == input) {
            printf("Usage: <word_index> <content> or ETIRW\n");
            continue;
        }
        if (send_line(ss, input) != 0) {
            client_log_error("WRITE", "send update failed");
            net_close(ss);
            return -1;
        }
    }
}

static int handle_write(const ClientCommand *cmd, sock_t sock) {
    const char *user = client_get_username();
    char kv[512];
    snprintf(kv, sizeof(kv), "filename=%s;sentence=%d;user=%s", cmd->filename, cmd->sentence_number, (user?user:""));

    ProtocolMessage resp; int rc = nm_send_kv_request(sock, "WRITE", kv, &resp);
    if (rc > 0) {
        char d[512]; snprintf(d, sizeof(d), "WRITE_ERR file=%s reason=%s", cmd->filename, resp.payload);
        client_log_error("NM_ERROR", d);
        printf("ERROR: %s\n", resp.payload);
        return 1;
    }
    if (rc != 0) {
        client_log_error("NM_IO", "WRITE transport/parse error");
        fprintf(stderr, "NM I/O error\n");
        return -1;
    }

    char ss_ip[64] = ""; char port_s[16] = "";
    if (!kv_get_val(resp.payload, "ss_ip", ss_ip, sizeof(ss_ip)) || !kv_get_val(resp.payload, "client_port", port_s, sizeof(port_s))) {
        client_log_error("WRITE", "NM missing ss_ip/client_port");
        printf("ERROR: NM missing ss endpoint\n");
        return 1;
    }
    unsigned long p = strtoul(port_s, NULL, 10);
    if (p == 0 || p > 65535) {
        printf("ERROR: bad client_port\n");
        return 1;
    }
    return start_write_session(ss_ip, (uint16_t)p, cmd->filename, cmd->sentence_number);
}

int client_handle_command(const ClientCommand *cmd, sock_t sock) {
    if (!cmd) return -1;
    switch (cmd->type) {
        case CMD_CREATE:
            return handle_create(cmd, sock);
        case CMD_DELETE:
            return handle_delete(cmd, sock);
        case CMD_READ:
            return handle_read(cmd, sock);
        case CMD_WRITE:
            return handle_write(cmd, sock);
        case CMD_STREAM:
            return handle_stream(cmd, sock);
        case CMD_VIEW:
        case CMD_UNDO:
            return handle_undo(cmd, sock);
        case CMD_INFO:
        case CMD_LIST:
        case CMD_ADDACCESS:
        case CMD_REMACCESS:
        case CMD_EXEC:
            return CLIENT_NOT_IMPL;
        case CMD_QUIT:
        case CMD_EMPTY:
            return 0;
        default:
            return -1;
    }
}

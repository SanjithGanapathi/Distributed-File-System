#define _POSIX_C_SOURCE 200112L
#include "ss_register.h"
#include "ss_net.h"
#include "protocol_common.h"
#include "protocol_util.h"
#include "log_common.h"
#include "ss_ip.h"

#include <stdio.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <limits.h>

static int collect_files_recursive(const char *root, char files[][256], int max_files, int *count) {
    DIR *d = opendir(root);
    if (!d) return -1;
    struct dirent *de;
    char full[PATH_MAX];
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        snprintf(full, sizeof(full), "%s/%s", root, name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            collect_files_recursive(full, files, max_files, count);
        } else if (S_ISREG(st.st_mode)) {
            if (*count < max_files) {
                strncpy(files[*count], name, 255);
                files[*count][255] = '\0';
                (*count)++;
            }
        }
    }
    closedir(d);
    return 0;
}

int ss_collect_files(const char *root, char files[][256], int max_files, int *out_count) {
    if (!root || !files || max_files <= 0 || !out_count) return -1;
    int cnt = 0;
    if (collect_files_recursive(root, files, max_files, &cnt) != 0) return -1;
    *out_count = cnt;
    return 0;
}

int ss_register_with_nm(const char *nm_host, uint16_t nm_port,
                        const char *ss_ip, uint16_t ss_nm_port, uint16_t ss_client_port,
                        const char *storage_root) {
    if (!nm_host || !ss_ip || !storage_root) return -1;

    // Collect files
    enum { MAX_FILES = 256 };
    char filebuf[MAX_FILES][256];
    int file_count = 0;
    if (ss_collect_files(storage_root, filebuf, MAX_FILES, &file_count) != 0) {
        log_error("REGISTER_PREP", "file collection failed");
        return -1;
    }

    // Map to pointer array for builder
    const char *fileptrs[MAX_FILES];
    for (int i = 0; i < file_count; ++i) fileptrs[i] = filebuf[i];

    char adv_ip[64];
    const char *use_ip = ss_ip;
    if (strcmp(use_ip, "auto") == 0 || strcmp(use_ip, "127.0.0.1") == 0 || strcmp(use_ip, "localhost") == 0 || strcmp(use_ip, "0.0.0.0") == 0) {
        if (ss_pick_ipv4_for_target(nm_host, nm_port, adv_ip, sizeof(adv_ip)) == 0) {
            use_ip = adv_ip;
        }
    }

    char payload[MAX_PAYLOAD_SIZE];
    if (build_ss_register_payload(payload, sizeof(payload), use_ip, ss_nm_port, ss_client_port, fileptrs, file_count) != 0) {
        log_error("REGISTER_PREP", "payload build failed");
        return -1;
    }

    // Connect to NM
    ss_sock_t s;
    if (ss_tcp_connect(nm_host, nm_port, &s) != 0) {
        log_error("REGISTER_CONNECT", "connect failed");
        return -1;
    }

    // Send REGISTER
    ProtocolMessage msg; memset(&msg, 0, sizeof(msg));
    msg.type = MSG_REGISTER;
    msg.sender = ROLE_STORAGE_SERVER;
    msg.target = ROLE_NAME_SERVER;
    strncpy(msg.payload, payload, sizeof(msg.payload)-1);
    msg.payload_length = (int)strlen(msg.payload);

    char line[MAX_MSG_SIZE];
    serialize_message(&msg, line);

    char logline[256];
    snprintf(logline, sizeof(logline), "nm=%s:%u ip=%s files=%d", nm_host, (unsigned)nm_port, use_ip, file_count);
    log_info("REGISTER_SEND", logline);

    if (ss_send_line(s, line) != 0) {
        log_error("REGISTER_SEND", "send failed");
        ss_net_close(s);
        return -1;
    }

    // Wait for 1-line reply
    char rbuf[MAX_MSG_SIZE];
    int r = ss_recv_line(s, rbuf, sizeof(rbuf));
    if (r <= 0) {
        log_error("REGISTER_RECV", "no response");
        ss_net_close(s);
        return -1;
    }

    ProtocolMessage resp; memset(&resp, 0, sizeof(resp));
    if (deserialize_message(rbuf, &resp) != 0) {
        log_error("REGISTER_PARSE", rbuf);
        ss_net_close(s);
        return -1;
    }

    if (resp.type == MSG_ACK) {
        log_info("REGISTER_ACK", resp.payload);
    } else if (resp.type == MSG_ERROR) {
        log_error("REGISTER_ERR", resp.payload);
        ss_net_close(s);
        return -1;
    } else {
        log_error("REGISTER_UNEXPECTED", rbuf);
        ss_net_close(s);
        return -1;
    }

    ss_net_close(s);
    return 0;
}

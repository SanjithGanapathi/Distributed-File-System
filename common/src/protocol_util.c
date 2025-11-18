#define _POSIX_C_SOURCE 200112L
#include "protocol_util.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

int build_ss_register_payload(
    char *out, size_t cap,
    const char *ip,
    uint16_t nm_port,
    uint16_t client_port,
    const char *const files[], int file_count) {
    if (!out || cap == 0 || !ip) return -1;
    // Do not include ip in the payload; NM will infer IP from registration socket
    int written = snprintf(out, cap, "nm_port=%u", (unsigned)nm_port);
    if (written < 0 || (size_t)written >= cap) return -1;
    size_t off = (size_t)written;
    if (client_port > 0) {
        int n = snprintf(out + off, cap - off, ";client_port=%u", (unsigned)client_port);
        if (n < 0 || off + (size_t)n >= cap) return -1;
        off += (size_t)n;
    }
    {
        int n = snprintf(out + off, cap - off, ";files=%d", file_count);
        if (n < 0 || off + (size_t)n >= cap) return -1;
        off += (size_t)n;
    }
    for (int i = 0; i < file_count; ++i) {
        if (!files || !files[i]) continue;
        int n = snprintf(out + off, cap - off, ";f%d=%s", i, files[i]);
        if (n < 0 || off + (size_t)n >= cap) return -1;
        off += (size_t)n;
    }
    return 0;
}

static int parse_kv_uint(const char *s, const char *key, uint16_t *out) {
    size_t klen = strlen(key);
    if (strncmp(s, key, klen) != 0 || s[klen] != '=') return -1;
    char *endp = NULL; long v = strtol(s + klen + 1, &endp, 10);
    if (endp == s + klen + 1 || v < 0 || v > 65535) return -1;
    *out = (uint16_t)v;
    return 0;
}

int parse_ss_register_payload(
    const char *payload,
    char *ip, size_t ip_cap,
    uint16_t *nm_port,
    uint16_t *client_port,
    char files[][256], int *file_count, int max_files) {
    if (!payload || !ip || ip_cap == 0 || !nm_port || !client_port || !file_count) return -1;

    // make a working copy
    char buf[4096];
    if (strlen(payload) >= sizeof(buf)) return -1;
    strcpy(buf, payload);

    int files_declared = -1;
    *file_count = 0;
    *nm_port = 0;
    *client_port = 0;
    ip[0] = '\0';

    // tokenize by ';'
    char *save = NULL;
    char *tok = strtok_r(buf, ";", &save);
    while (tok) {
        if (strncmp(tok, "ip=", 3) == 0) {
            strncpy(ip, tok + 3, ip_cap - 1); ip[ip_cap - 1] = '\0';
        } else if (strncmp(tok, "nm_port=", 8) == 0) {
            if (parse_kv_uint(tok, "nm_port", nm_port) != 0) return -1;
        } else if (strncmp(tok, "client_port=", 12) == 0) {
            if (parse_kv_uint(tok, "client_port", client_port) != 0) return -1;
        } else if (strncmp(tok, "files=", 6) == 0) {
            char *endp = NULL; long v = strtol(tok + 6, &endp, 10);
            if (endp == tok + 6 || v < 0 || v > max_files) return -1;
            files_declared = (int)v;
        } else if (tok[0] == 'f' && isdigit((unsigned char)tok[1])) {
            // f<idx>=name
            char *eq = strchr(tok, '=');
            if (!eq) return -1;
            int idx = atoi(tok + 1);
            if (idx < 0 || idx >= max_files) return -1;
            strncpy(files[idx], eq + 1, 255);
            files[idx][255] = '\0';
            if (idx + 1 > *file_count) *file_count = idx + 1;
        }
        tok = strtok_r(NULL, ";", &save);
    }

    if (files_declared >= 0 && *file_count != files_declared) {
        // not a hard error; allow mismatch for initial step
    }
    return 0;
}

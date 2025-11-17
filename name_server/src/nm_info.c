#include "../include/nm_info.h"
#include <arpa/inet.h>

static void format_perms_locked(struct FileMetadata *meta, char *out, size_t out_len) {
    if (!out || out_len == 0) return;
    out[0] = '\0';
    struct PermissionEntry *p = meta ? meta->permissions_head : NULL;
    size_t used = 0;
    while (p) {
        const char *mode = (p->permission >= 2) ? "RW" : (p->permission == 1 ? "R" : NULL);
        if (mode) {
            int n = snprintf(out + used, (used < out_len ? out_len - used : 0),
                             used > 0 ? ",%s:%s" : "%s:%s", p->username, mode);
            if (n < 0) break;
            if ((size_t)n >= (out_len - used)) { used = out_len - 1; break; }
            used += (size_t)n;
        }
        p = p->next;
    }
}

int nm_handle_info(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port,
                   const char *filename) {
    if (!ctx || client_fd < 0 || !filename || !*filename) {
        send_client_error(client_fd, "missing_filename", NULL);
        return -1;
    }

    char ss_ip[INET_ADDRSTRLEN] = "";
    int ss_nm_port = -1;
    char creator[128] = "";
    char perms[512]; perms[0] = '\0';

    // Read metadata under lock and copy what we need
    pthread_mutex_lock(&g_file_table_lock);
    struct FileMetadata *meta = g_file_table ? ht_get(g_file_table, filename) : NULL;
    if (!meta) {
        pthread_mutex_unlock(&g_file_table_lock);
        char extra[256]; snprintf(extra, sizeof(extra), "filename=%s", filename);
        send_client_error(client_fd, "file_not_found", extra);
        return -1;
    }
    if (meta->storage_server_ip) {
        strncpy(ss_ip, meta->storage_server_ip, sizeof(ss_ip) - 1);
        ss_ip[sizeof(ss_ip) - 1] = '\0';
    }
    ss_nm_port = meta->ss_ns_port;
    if (meta->creator_username) {
        strncpy(creator, meta->creator_username, sizeof(creator) - 1);
        creator[sizeof(creator) - 1] = '\0';
    }
    format_perms_locked(meta, perms, sizeof(perms));
    pthread_mutex_unlock(&g_file_table_lock);

    if (!ss_ip[0] || ss_nm_port <= 0) {
        send_client_error(client_fd, "storage_unavailable", NULL);
        return -1;
    }

    // Build storage target
    struct storage_server_entry target;
    memset(&target, 0, sizeof(target));
    strncpy(target.ip, ss_ip, sizeof(target.ip) - 1);
    target.ip[sizeof(target.ip) - 1] = '\0';
    target.nm_port = ss_nm_port;

    // Build request to storage: cmd=INFO;filename=...
    ProtocolMessage req;
    memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST;
    req.sender = ROLE_CLIENT;
    req.target = ROLE_STORAGE_SERVER;
    req.payload_length = snprintf(req.payload, sizeof(req.payload),
                                  "cmd=INFO;filename=%s", filename);
    if (req.payload_length < 0) req.payload_length = 0;

    ProtocolMessage stor_resp;
    memset(&stor_resp, 0, sizeof(stor_resp));
    int frc = storage_forward_request(&target, &req, &stor_resp);
    if (frc == -2) {
        char extra[256]; snprintf(extra, sizeof(extra), "ip=%s;port=%d", target.ip, target.nm_port);
        send_client_error(client_fd, "storage_unreachable", extra);
        return -1;
    }
    /* Accept success when storage returns ACK (frc==0) or a RESPONSE payload with details */
    if (!(frc == 0 && stor_resp.type == MSG_ACK) && !(stor_resp.type == MSG_RESPONSE)) {
        const char *payload = (stor_resp.type == MSG_ERROR && stor_resp.payload) ? stor_resp.payload : NULL;
        send_client_error(client_fd, "storage_error", payload);
        return -1;
    }

    // Expect stor_resp.payload contains: time_of_creation, last_edit_time, filesize
    // Compose client response including creator and perms from hashtable
    ProtocolMessage client_resp;
    memset(&client_resp, 0, sizeof(client_resp));
    client_resp.type = MSG_RESPONSE;
    client_resp.sender = ROLE_NAME_SERVER;
    client_resp.target = ROLE_CLIENT;

    // Safely parse/forward storage payload: just append known keys, do not mutate
    // We assume stor_resp.payload already has 'time_of_creation', 'last_edit_time', 'filesize'
    client_resp.payload_length = snprintf(client_resp.payload, sizeof(client_resp.payload),
                                          "cmd=INFO;filename=%s;%s;creator=%s;perms=%s",
                                          filename,
                                          stor_resp.payload ? stor_resp.payload : "",
                                          creator[0] ? creator : "",
                                          perms);
    if (client_resp.payload_length < 0) {
        client_resp.payload_length = 0;
        client_resp.payload[0] = '\0';
    }

    return send_message(client_fd, &client_resp);
}

int nm_try_handle_info_plain(struct connection_ctx *ctx,
                             int client_fd,
                             const char *peer_ip,
                             int peer_port,
                             const char *payload) {
    if (!payload) return 0;
    // Expect: INFO <filename>
    char copy[MAX_PAYLOAD_SIZE];
    strncpy(copy, payload, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';
    trim_trailing_whitespace(copy);

    char *save = NULL;
    char *op = strtok_r(copy, " \t\r\n", &save);
    if (!op) return 0;
    for (char *p = op; *p; ++p) *p = (char)toupper((unsigned char)*p);
    if (strcmp(op, "INFO") != 0) return 0;
    char *fname = strtok_r(NULL, " \t\r\n", &save);
    if (!fname) {
        send_client_error(client_fd, "missing_filename", NULL);
        return -1;
    }
    return nm_handle_info(ctx, client_fd, peer_ip, peer_port, fname);
}

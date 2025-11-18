#include "../include/nm_view.h"
#include "../include/nm_helpers.h"

static int get_owner_for_file(const char *filename, char *owner_out, size_t owner_len) {
    if (!owner_out || owner_len == 0) return -1;
    owner_out[0] = '\0';
    if (!filename || !*filename) return -1;
    pthread_mutex_lock(&g_file_table_lock);
    struct FileMetadata *meta = g_file_table ? ht_get(g_file_table, filename) : NULL;
    if (meta && meta->creator_username) {
        strncpy(owner_out, meta->creator_username, owner_len - 1);
        owner_out[owner_len - 1] = '\0';
        pthread_mutex_unlock(&g_file_table_lock);
        return 0;
    }
    pthread_mutex_unlock(&g_file_table_lock);
    return -1;
}

static int user_has_readable(const char *filename, const char *user) {
    if (!user || !*user) return 0;
    int ok = 0;
    pthread_mutex_lock(&g_file_table_lock);
    struct FileMetadata *meta = g_file_table ? ht_get(g_file_table, filename) : NULL;
    if (meta) {
        const char *creator = meta->creator_username ? meta->creator_username : "";
        if (creator[0] && strcmp(creator, user) == 0) ok = 1;
        else if (permissions_get(meta, user) >= 1) ok = 1;
    }
    pthread_mutex_unlock(&g_file_table_lock);
    return ok;
}

static void collect_files(const char *user, bool list_all, char ***names_out, size_t *count_out) {
    *names_out = NULL; *count_out = 0;
    size_t cap = 0;
    pthread_mutex_lock(&g_file_table_lock);
    if (!g_file_table) {
        pthread_mutex_unlock(&g_file_table_lock);
        return;
    }
    for (int i = 0; i < g_file_table->size; ++i) {
        struct HashNode *node = g_file_table->buckets[i];
        while (node) {
            const char *fname = node->key;
            int include = 0;
            if (list_all) include = 1;
            else {
                const char *creator = node->value.creator_username ? node->value.creator_username : "";
                if (creator[0] && user && strcmp(creator, user) == 0) include = 1;
                else if (permissions_get(&node->value, user) >= 1) include = 1;
            }
            if (include) {
                if (*count_out == cap) {
                    size_t ncap = cap ? cap * 2 : 64;
                    char **nn = realloc(*names_out, ncap * sizeof(char*));
                    if (!nn) { node = node->next; continue; }
                    *names_out = nn; cap = ncap;
                }
                (*names_out)[*count_out] = strdup(fname);
                if ((*names_out)[*count_out]) (*count_out)++;
            }
            node = node->next;
        }
    }
    pthread_mutex_unlock(&g_file_table_lock);
}

static int send_view_stop(int client_fd) {
    ProtocolMessage stop;
    memset(&stop, 0, sizeof(stop));
    stop.type = MSG_ACK;
    stop.sender = ROLE_NAME_SERVER;
    stop.target = ROLE_CLIENT;
    stop.payload_length = snprintf(stop.payload, sizeof(stop.payload), "cmd=VIEW_STOP");
    if (stop.payload_length < 0) { stop.payload_length = 0; stop.payload[0] = '\0'; }
    return send_message(client_fd, &stop);
}

static int send_list_chunks(int client_fd, char **names, size_t count) {
    size_t idx = 0;
    while (idx < count) {
        char files_buf[MAX_PAYLOAD_SIZE];
        size_t used = 0;
        size_t this_count = 0;
        files_buf[0] = '\0';
        while (idx < count) {
            const char *fname = names[idx];
            size_t need = strlen(fname) + (this_count > 0 ? 1 : 0);
            if (used + need + 1 >= sizeof(files_buf)) break;
            if (this_count > 0) files_buf[used++] = ',';
            strncpy(files_buf + used, fname, sizeof(files_buf) - used - 1);
            used += strlen(fname);
            this_count++; idx++;
        }

        ProtocolMessage out;
        memset(&out, 0, sizeof(out));
        out.type = MSG_DATA;
        out.sender = ROLE_NAME_SERVER;
        out.target = ROLE_CLIENT;
        out.payload_length = snprintf(out.payload, sizeof(out.payload),
                                      "cmd=VIEW;mode=list;count=%zu;files=%s",
                                      this_count, files_buf);
        if (out.payload_length < 0) out.payload_length = 0;
        nm_log_event(LOG_CLIENT_RESPONSE, "VIEW list chunk count=%zu", this_count);
        int rc = send_message(client_fd, &out);
        if (rc != 0) return rc;
    }
    return 0;
}

struct group_entry {
    char ip[INET_ADDRSTRLEN];
    int nm_port;
    size_t count;
    size_t cap;
    char **files;
};

static struct group_entry *find_or_add_group(struct group_entry **groups, size_t *gcount, size_t *gcap, const char *ip, int nm_port) {
    for (size_t i = 0; i < *gcount; ++i) {
        if ((*groups)[i].nm_port == nm_port && strcmp((*groups)[i].ip, ip) == 0) return &(*groups)[i];
    }
    if (*gcount == *gcap) {
        size_t ncap = *gcap ? *gcap * 2 : 8;
        struct group_entry *ng = realloc(*groups, ncap * sizeof(struct group_entry));
        if (!ng) return NULL;
        *groups = ng; *gcap = ncap;
    }
    struct group_entry *ge = &(*groups)[(*gcount)++];
    memset(ge, 0, sizeof(*ge));
    strncpy(ge->ip, ip, sizeof(ge->ip) - 1);
    ge->nm_port = nm_port;
    ge->files = NULL; ge->count = 0; ge->cap = 0;
    return ge;
}

static void group_files_by_ss(char **names, size_t count, struct group_entry **groups, size_t *gcount) {
    *groups = NULL; *gcount = 0; size_t gcap = 0;
    pthread_mutex_lock(&g_file_table_lock);
    for (size_t i = 0; i < count; ++i) {
        const char *fname = names[i];
        struct FileMetadata *meta = g_file_table ? ht_get(g_file_table, fname) : NULL;
        if (!meta || !meta->storage_server_ip || !meta->ss_ns_port) continue;
        struct group_entry *ge = find_or_add_group(groups, gcount, &gcap, meta->storage_server_ip, meta->ss_ns_port);
        if (!ge) continue;
        if (ge->count == ge->cap) {
            size_t ncap = ge->cap ? ge->cap * 2 : 16;
            char **nf = realloc(ge->files, ncap * sizeof(char*));
            if (!nf) continue;
            ge->files = nf; ge->cap = ncap;
        }
        ge->files[ge->count++] = strdup(fname);
    }
    pthread_mutex_unlock(&g_file_table_lock);
}

static int forward_view_info_batch(const char *ip, int nm_port, char **files, size_t start, size_t end, ProtocolMessage *resp_out) {
    struct storage_server_entry target;
    memset(&target, 0, sizeof(target));
    strncpy(target.ip, ip, sizeof(target.ip) - 1);
    target.nm_port = nm_port;

    ProtocolMessage req;
    memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST;
    req.sender = ROLE_CLIENT;
    req.target = ROLE_STORAGE_SERVER;

    char files_buf[MAX_PAYLOAD_SIZE];
    size_t used = 0;
    for (size_t i = start; i < end; ++i) {
        const char *f = files[i];
        size_t need = strlen(f) + (i > start ? 1 : 0);
        if (used + need + 1 >= sizeof(files_buf)) break;
        if (i > start) files_buf[used++] = ',';
        strncpy(files_buf + used, f, sizeof(files_buf) - used - 1);
        used += strlen(f);
    }
    files_buf[used] = '\0';

    req.payload_length = snprintf(req.payload, sizeof(req.payload),
                                  "cmd=VIEW_INFO;count=%zu;files=%s",
                                  (end - start), files_buf);
    if (req.payload_length < 0) req.payload_length = 0;

    ProtocolMessage stor_resp;
    memset(&stor_resp, 0, sizeof(stor_resp));
    int frc = storage_forward_request(&target, &req, &stor_resp);
    if (frc == -2) {
        return -2;
    }
    if (!(frc == 0 && stor_resp.type == MSG_ACK) && !(stor_resp.type == MSG_RESPONSE)) {
        return -1;
    }
    if (resp_out) *resp_out = stor_resp;
    return 0;
}

static int send_long_items_to_client(int client_fd, const char *items_with_owner) {
    ProtocolMessage out;
    memset(&out, 0, sizeof(out));
    out.type = MSG_DATA;
    out.sender = ROLE_NAME_SERVER;
    out.target = ROLE_CLIENT;
    out.payload_length = snprintf(out.payload, sizeof(out.payload),
                                  "cmd=VIEW;mode=long;count=0;items=%s",
                                  items_with_owner ? items_with_owner : "");
    if (out.payload_length < 0) out.payload_length = 0;
    nm_log_event(LOG_CLIENT_RESPONSE, "VIEW long chunk");
    return send_message(client_fd, &out);
}

static void append_owner_to_items(const char *items, char *out, size_t out_len) {
    out[0] = '\0';
    if (!items) return;
    char copy[MAX_PAYLOAD_SIZE];
    strncpy(copy, items, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    char *save = NULL;
    char *entry = strtok_r(copy, "|", &save);
    int first = 1;
    while (entry) {
        char fname[256] = "";
        const char *fp = strstr(entry, "filename=");
        if (fp) {
            fp += strlen("filename=");
            size_t i = 0;
            while (fp[i] && fp[i] != ',' && i + 1 < sizeof(fname)) { fname[i] = fp[i]; i++; }
            fname[i] = '\0';
        }
        char owner[256] = "";
        get_owner_for_file(fname, owner, sizeof(owner));
        if (!first) strncat(out, "|", out_len - strlen(out) - 1);
        strncat(out, entry, out_len - strlen(out) - 1);
        if (owner[0]) {
            strncat(out, ",owner=", out_len - strlen(out) - 1);
            strncat(out, owner, out_len - strlen(out) - 1);
        } else {
            strncat(out, ",owner=", out_len - strlen(out) - 1);
        }
        first = 0;
        entry = strtok_r(NULL, "|", &save);
    }
}

int nm_handle_view(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port,
                   bool list_all,
                   bool long_list) {
    (void)peer_ip; (void)peer_port;
    if (!ctx) return -1;
    const char *user = ctx->client_username;

    char **names = NULL; size_t ncount = 0;
    collect_files(user, list_all, &names, &ncount);

    if (!long_list) {
        int rc = send_list_chunks(client_fd, names, ncount);
        for (size_t i = 0; i < ncount; ++i) free(names[i]);
        free(names);
        if (rc == 0) rc = send_view_stop(client_fd);
        return rc;
    }

    struct group_entry *groups = NULL; size_t gcount = 0;
    group_files_by_ss(names, ncount, &groups, &gcount);

    for (size_t gi = 0; gi < gcount; ++gi) {
        struct group_entry *g = &groups[gi];
        size_t start = 0;
        while (start < g->count) {
            size_t end = start + 5;
            if (end > g->count) end = g->count;
            ProtocolMessage stor_resp;
            int frc = forward_view_info_batch(g->ip, g->nm_port, g->files, start, end, &stor_resp);
            if (frc == -2) {
                char extra[256]; snprintf(extra, sizeof(extra), "ip=%s;port=%d", g->ip, g->nm_port);
                send_client_error(client_fd, "storage_unreachable", extra);
                // continue to other groups/batches
            } else if (frc != 0) {
                send_client_error(client_fd, "storage_error", NULL);
            } else {
                char items_with_owner[MAX_PAYLOAD_SIZE];
                const char *items_pos = strstr(stor_resp.payload ? stor_resp.payload : "", "items=");
                if (items_pos) {
                    items_pos += strlen("items=");
                    append_owner_to_items(items_pos, items_with_owner, sizeof(items_with_owner));
                } else {
                    items_with_owner[0] = '\0';
                }
                send_long_items_to_client(client_fd, items_with_owner);
            }
            start = end;
        }
    }

    for (size_t i = 0; i < ncount; ++i) free(names[i]);
    free(names);
    for (size_t gi = 0; gi < gcount; ++gi) {
        for (size_t i = 0; i < groups[gi].count; ++i) free(groups[gi].files[i]);
        free(groups[gi].files);
    }
    free(groups);

    return send_view_stop(client_fd);
}

int nm_try_handle_view_plain(struct connection_ctx *ctx,
                             int client_fd,
                             const char *peer_ip,
                             int peer_port,
                             const char *payload) {
    if (!payload) return 0;
    char copy[MAX_PAYLOAD_SIZE];
    strncpy(copy, payload, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';
    trim_trailing_whitespace(copy);

    char *save = NULL;
    char *op = strtok_r(copy, " \t\r\n", &save);
    if (!op) return 0;
    for (char *p = op; *p; ++p) *p = (char)toupper((unsigned char)*p);
    if (strcmp(op, "VIEW") != 0) return 0;

    int list_all = 0, long_list = 0;
    char *flag = NULL;
    while ((flag = strtok_r(NULL, " \t\r\n", &save)) != NULL) {
        if (strcmp(flag, "-a") == 0 || strcmp(flag, "-A") == 0) list_all = 1;
        else if (strcmp(flag, "-l") == 0 || strcmp(flag, "-L") == 0) long_list = 1;
    }

    return nm_handle_view(ctx, client_fd, peer_ip, peer_port, list_all, long_list);
}

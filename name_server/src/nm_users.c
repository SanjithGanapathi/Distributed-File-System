#include "../include/nm_users.h"

static pthread_mutex_t g_users_lock = PTHREAD_MUTEX_INITIALIZER;
static char **g_users = NULL;
static size_t g_users_count = 0;
static size_t g_users_cap = 0;

void users_init(void) {
    pthread_mutex_lock(&g_users_lock);
    g_users = NULL;
    g_users_count = 0;
    g_users_cap = 0;
    pthread_mutex_unlock(&g_users_lock);
}

void users_shutdown(void) {
    pthread_mutex_lock(&g_users_lock);
    if (g_users) {
        for (size_t i = 0; i < g_users_count; ++i) {
            free(g_users[i]);
        }
        free(g_users);
    }
    g_users = NULL;
    g_users_count = 0;
    g_users_cap = 0;
    pthread_mutex_unlock(&g_users_lock);
}

static int users_find_locked(const char *username) {
    if (!username || !*username) return -1;
    for (size_t i = 0; i < g_users_count; ++i) {
        if (g_users[i] && strcmp(g_users[i], username) == 0) return (int)i;
    }
    return -1;
}

int users_add(const char *username) {
    if (!username || !*username) return -1;
    pthread_mutex_lock(&g_users_lock);
    if (users_find_locked(username) >= 0) {
        pthread_mutex_unlock(&g_users_lock);
        return 0; /* already present */
    }
    if (g_users_count == g_users_cap) {
        size_t ncap = g_users_cap ? g_users_cap * 2 : 16;
        char **narr = realloc(g_users, ncap * sizeof(char*));
        if (!narr) {
            pthread_mutex_unlock(&g_users_lock);
            return -1;
        }
        g_users = narr;
        for (size_t i = g_users_cap; i < ncap; ++i) g_users[i] = NULL;
        g_users_cap = ncap;
    }
    char *copy = strdup(username);
    if (!copy) {
        pthread_mutex_unlock(&g_users_lock);
        return -1;
    }
    g_users[g_users_count++] = copy;
    pthread_mutex_unlock(&g_users_lock);
    nm_log_event(LOG_CLIENT_REGISTER, "user_added username=%s", username);
    return 1; /* added */
}

int users_serialize(char *out, size_t out_len) {
    if (!out || out_len == 0) return 0;
    pthread_mutex_lock(&g_users_lock);
    size_t used = 0; int count = 0;
    for (size_t i = 0; i < g_users_count; ++i) {
        if (!g_users[i]) continue;
        int n = snprintf(out + used, (used < out_len ? out_len - used : 0),
                         (used > 0 ? ",%s" : "%s"), g_users[i]);
        if (n < 0) break;
        if ((size_t)n >= (out_len - used)) { used = out_len - 1; break; }
        used += (size_t)n;
        count++;
    }
    pthread_mutex_unlock(&g_users_lock);
    return count;
}

int nm_handle_list(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port) {
    (void)ctx; (void)peer_ip; (void)peer_port;
    char users_buf[MAX_PAYLOAD_SIZE];
    users_buf[0] = '\0';
    int count = users_serialize(users_buf, sizeof(users_buf));

    ProtocolMessage resp;
    memset(&resp, 0, sizeof(resp));
    resp.type = MSG_ACK;
    resp.sender = ROLE_NAME_SERVER;
    resp.target = ROLE_CLIENT;
    resp.payload_length = snprintf(resp.payload, sizeof(resp.payload),
                                   "cmd=LIST;users=%s;count=%d",
                                   users_buf, count);
    if (resp.payload_length < 0) {
        resp.payload_length = 0;
        resp.payload[0] = '\0';
    }
    nm_log_event(LOG_CLIENT_RESPONSE, "LIST count=%d", count);
    return send_message(client_fd, &resp);
}

int nm_try_handle_list_plain(struct connection_ctx *ctx,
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
    if (strcmp(op, "LIST") != 0) return 0;
    return nm_handle_list(ctx, client_fd, peer_ip, peer_port);
}

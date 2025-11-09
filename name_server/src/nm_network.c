/*
 * nm_network.c
 *
 * Network subsystem for the name-server.
 * - Listens for TCP client connections on a configurable port.
 * - Spawns a detached pthread per client to handle its lifecycle.
 *
 * Implementation notes:
 * - Uses a simple line-delimited protocol (messages end with '\\n').
 * - First application-level message from a client is expected to be a
 *   REGISTER message. We parse it and extract username from the payload.
 */

#include "../include/nm_network.h"
#include "../../common/include/protocol_common.h"

#define MAX_STORAGE_SERVERS 32

static int client_listen_fd = -1;
static int storage_listen_fd = -1;
static volatile sig_atomic_t nm_running = 0;

struct storage_server_entry {
    char ip[INET_ADDRSTRLEN];
    int nm_port;
    int client_port;
    bool active;
};

static pthread_mutex_t storage_lock = PTHREAD_MUTEX_INITIALIZER;
static struct storage_server_entry storage_servers[MAX_STORAGE_SERVERS];
static size_t storage_server_count = 0;
static size_t storage_rr_index = 0;

static void storage_dump_registry(const char *tag) {
    pthread_mutex_lock(&storage_lock);
    fprintf(stderr, "[storage_dump] %s: count=%zu, rr_index=%zu\n",
            tag ? tag : "?", storage_server_count, storage_rr_index);
    for (size_t i = 0; i < storage_server_count; ++i) {
        const struct storage_server_entry *e = &storage_servers[i];
        fprintf(stderr, "  [%zu] active=%d ip=%s nm_port=%d client_port=%d\n",
                i, e->active ? 1 : 0,
                e->ip[0] ? e->ip : "(none)",
                e->nm_port, e->client_port);
    }
    pthread_mutex_unlock(&storage_lock);
}

static ssize_t storage_register_entry(const char *ip, int nm_port, int client_port) {
    ssize_t registered_index = -1;

    if (!ip) {
        return -1;
    }

    pthread_mutex_lock(&storage_lock);
    size_t idx = SIZE_MAX;
    for (size_t i = 0; i < storage_server_count; ++i) {
        if (strcmp(storage_servers[i].ip, ip) == 0 && storage_servers[i].nm_port == nm_port) {
            idx = i;
            break;
        }
    }

    if (idx == SIZE_MAX) {
        if (storage_server_count >= MAX_STORAGE_SERVERS) {
            fprintf(stderr, "Storage registry full (%d entries)\n", MAX_STORAGE_SERVERS);
        } else {
            idx = storage_server_count++;
        }
    }

    if (idx != SIZE_MAX) {
        struct storage_server_entry *entry = &storage_servers[idx];
        memset(entry, 0, sizeof(*entry));
        strncpy(entry->ip, ip, sizeof(entry->ip) - 1);
        entry->ip[sizeof(entry->ip) - 1] = '\0';
        entry->nm_port = nm_port;
        entry->client_port = client_port;
        entry->active = true;
        if (storage_rr_index >= storage_server_count) {
            storage_rr_index = 0;
        }
        registered_index = (ssize_t)idx;
    }

    pthread_mutex_unlock(&storage_lock);
    if (registered_index >= 0) {
        storage_dump_registry("after_register");
    }
    return registered_index;
}

static bool storage_select_round_robin(struct storage_server_entry *out, ssize_t *index_out) {
    if (!out) return false;

    bool found = false;
    pthread_mutex_lock(&storage_lock);
    if (storage_server_count > 0) {
        if (storage_rr_index >= storage_server_count) {
            storage_rr_index = 0;
        }
        size_t attempts = storage_server_count;
        size_t idx = storage_rr_index;
        while (attempts-- > 0) {
            const struct storage_server_entry *candidate = &storage_servers[idx];
            if (candidate->active) {
                *out = *candidate;
                storage_rr_index = (idx + 1) % storage_server_count;
                if (index_out) {
                    *index_out = (ssize_t)idx;
                }
                found = true;
                break;
            }
            idx = (idx + 1) % storage_server_count;
        }
        if (!found) {
            storage_rr_index = 0;
        }
    }
    pthread_mutex_unlock(&storage_lock);
    if (!found) {
        storage_dump_registry("select_failed");
    }
    return found;
}

/* Helper: close listen sockets (idempotent) */
static void safe_close_listen(void) {
    if (client_listen_fd >= 0) {
        close(client_listen_fd);
        client_listen_fd = -1;
    }
    if (storage_listen_fd >= 0) {
        close(storage_listen_fd);
        storage_listen_fd = -1;
    }
}

/* Common helper to create, bind and listen on a TCP socket */
static int setup_listener(const char *bind_ip, uint16_t port, const char *tag) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }

    int opt = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        close(fd);
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);

    if (!bind_ip || strcmp(bind_ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else {
        if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
            fprintf(stderr, "[%s] Invalid bind IP '%s'\n", tag, bind_ip ? bind_ip : "(null)");
            close(fd);
            return -1;
        }
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "[%s] bind failed: ", tag);
        perror("");
        close(fd);
        return -1;
    }

    if (listen(fd, 16) < 0) {
        fprintf(stderr, "[%s] listen failed: ", tag);
        perror("");
        close(fd);
        return -1;
    }

    return fd;
}

/* Parse username from body string like "username=alice" or "foo=bar;username=alice;..."
 * Returns 0 on success and writes to out (max_out_len), -1 if not found.
 */
static int parse_username_from_body(const char *body, char *out, size_t max_out_len) {
    if (!body || !out) return -1;
    const char *p = strstr(body, "username=");
    if (!p) return -1;
    p += strlen("username=");
    size_t i = 0;
    while (*p && *p != '&' && *p != ';' && *p != '\n' && *p != '\r' && i + 1 < max_out_len) {
        out[i++] = *p++;
    }
    if (i == 0) return -1;
    out[i] = '\0';
    return 0;
}

enum connection_type {
    CONN_CLIENT,
    CONN_STORAGE_SERVER
};

/* Structure passed to connection thread */
struct connection_ctx {
    int fd;
    enum connection_type type;
    bool registered;
    char client_username[MAX_USERNAME_LEN];
    struct storage_server_entry storage_info;
    ssize_t storage_registry_index;
    struct sockaddr_storage peer_addr;
    socklen_t peer_addr_len;
};

/* Cleanly free connection context */
static void free_connection_ctx(struct connection_ctx *ctx) {
    if (!ctx) return;
    if (ctx->fd >= 0) close(ctx->fd);
    free(ctx);
}

/* Print peer ip:port into provided buffers; returns 0 on success */
static int peer_ip_port(const struct sockaddr *sa, char *ipbuf, size_t iplen, int *port) {
    if (!sa || !ipbuf || !port) return -1;
    if (sa->sa_family == AF_INET) {
        struct sockaddr_in *sin = (struct sockaddr_in *)sa;
        if (!inet_ntop(AF_INET, &sin->sin_addr, ipbuf, iplen)) return -1;
        *port = ntohs(sin->sin_port);
    } else if (sa->sa_family == AF_INET6) {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)sa;
        if (!inet_ntop(AF_INET6, &sin6->sin6_addr, ipbuf, iplen)) return -1;
        *port = ntohs(sin6->sin6_port);
    } else {
        return -1;
    }
    return 0;
}

static void trim_trailing_whitespace(char *str) {
    if (!str) return;
    size_t len = strlen(str);
    while (len > 0 && isspace((unsigned char)str[len - 1])) {
        str[--len] = '\0';
    }
}

static char *skip_leading_whitespace(char *str) {
    if (!str) return NULL;
    while (*str && isspace((unsigned char)*str)) {
        ++str;
    }
    return str;
}

static int extract_payload_value(const char *payload, const char *key, char *out, size_t out_len) {
    if (!payload || !key || !out || out_len == 0) return -1;

    char copy[MAX_PAYLOAD_SIZE];
    strncpy(copy, payload, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    char *saveptr = NULL;
    for (char *token = strtok_r(copy, ";", &saveptr);
         token != NULL;
         token = strtok_r(NULL, ";", &saveptr)) {
        token = skip_leading_whitespace(token);
        if (!token || *token == '\0') continue;
        char *eq = strchr(token, '=');
        if (!eq) continue;
        *eq = '\0';
        char *token_key = skip_leading_whitespace(token);
        char *value = skip_leading_whitespace(eq + 1);
        trim_trailing_whitespace(token_key);
        trim_trailing_whitespace(value);
        if (strcmp(token_key, key) == 0) {
            strncpy(out, value, out_len - 1);
            out[out_len - 1] = '\0';
            return 0;
        }
    }
    return -1;
}

#define MAX_SS_FILES 256

static int handle_storage_registration_payload(const ProtocolMessage *pm,
                                               const char *peer_ip,
                                               int peer_port,
                                               struct storage_server_entry *info_out) {
    if (!pm) return -1;

    char payload_copy[MAX_PAYLOAD_SIZE];
    strncpy(payload_copy, pm->payload, sizeof(payload_copy) - 1);
    payload_copy[sizeof(payload_copy) - 1] = '\0';
    trim_trailing_whitespace(payload_copy);

    char ss_ip[INET_ADDRSTRLEN] = "";
    int ss_nm_port = -1;
    int ss_client_port = -1;
    int expected_files = -1;
    size_t listed_files = 0;
    char file_names[MAX_SS_FILES][MAX_FILENAME_LEN];

    char *saveptr = NULL;
    for (char *token = strtok_r(payload_copy, ";", &saveptr);
         token != NULL;
         token = strtok_r(NULL, ";", &saveptr)) {
        token = skip_leading_whitespace(token);
        if (!token || *token == '\0') continue;
        char *eq = strchr(token, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = skip_leading_whitespace(token);
        char *value = skip_leading_whitespace(eq + 1);
        trim_trailing_whitespace(key);
        trim_trailing_whitespace(value);

        if (strcmp(key, "ip") == 0) {
            strncpy(ss_ip, value, sizeof(ss_ip) - 1);
            ss_ip[sizeof(ss_ip) - 1] = '\0';
        } else if (strcmp(key, "nm_port") == 0) {
            ss_nm_port = (int)strtol(value, NULL, 10);
        } else if (strcmp(key, "client_port") == 0) {
            ss_client_port = (int)strtol(value, NULL, 10);
        } else if (strcmp(key, "files") == 0) {
            expected_files = (int)strtol(value, NULL, 10);
        } else if (key[0] == 'f' && isdigit((unsigned char)key[1])) {
            if (listed_files < MAX_SS_FILES) {
                strncpy(file_names[listed_files], value, MAX_FILENAME_LEN - 1);
                file_names[listed_files][MAX_FILENAME_LEN - 1] = '\0';
                listed_files++;
            } else {
                fprintf(stderr, "Storage registration listed more than %d files; truncating\n", MAX_SS_FILES);
            }
        }
    }

    if (ss_nm_port < 0) {
        fprintf(stderr, "Storage registration missing required field (nm_port)\n");
        return -1;
    }

    printf("Storage server registered from %s:%d -> ip=%s, nm_port=%d, client_port=%d, files=%d\n",
           peer_ip ? peer_ip : "?", peer_port,
           ss_ip[0] ? ss_ip : peer_ip ? peer_ip : "?",
           ss_nm_port,
           ss_client_port > 0 ? ss_client_port : peer_port,
           expected_files >= 0 ? expected_files : (int)listed_files);
    for (size_t i = 0; i < listed_files; ++i) {
        printf("  file[%zu]=%s\n", i, file_names[i]);
    }
    if (expected_files >= 0 && expected_files != (int)listed_files) {
        printf("  (Warning: payload reported files=%d but listed %zu entries)\n",
               expected_files, listed_files);
    }
    fflush(stdout);

    if (info_out) {
        memset(info_out, 0, sizeof(*info_out));
        strncpy(info_out->ip, ss_ip[0] ? ss_ip : (peer_ip ? peer_ip : ""), sizeof(info_out->ip) - 1);
        info_out->ip[sizeof(info_out->ip) - 1] = '\0';
        info_out->nm_port = ss_nm_port;
        info_out->client_port = ss_client_port > 0 ? ss_client_port : peer_port;
        info_out->active = true;
    }

    return 0;
}

/* Per-connection thread routine */
static int forward_request_to_storage(const struct storage_server_entry *target,
                                      const ProtocolMessage *request,
                                      ProtocolMessage *ack_out) {
    if (!target || !request) return -1;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        perror("socket (storage forward)");
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)target->nm_port);
    if (inet_pton(AF_INET, target->ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid storage server IP '%s'\n", target->ip);
        close(sock);
        return -1;
    }

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("connect storage");
        close(sock);
        return -1;
    }

    char outbuf[MAX_MSG_SIZE];
    serialize_message(request, outbuf);
    size_t to_send = strlen(outbuf);
    ssize_t sent = send(sock, outbuf, to_send, 0);
    if (sent < 0 || (size_t)sent != to_send) {
        perror("send storage request");
        close(sock);
        return -1;
    }

    char inbuf[MAX_MSG_SIZE];
    size_t used = 0;
    int rc = -1;
    while (used < sizeof(inbuf) - 1) {
        ssize_t r = recv(sock, inbuf + used, sizeof(inbuf) - 1 - used, 0);
        if (r > 0) {
            used += (size_t)r;
            inbuf[used] = '\0';
            char *nl = strchr(inbuf, '\n');
            if (nl) {
                *nl = '\0';
                ProtocolMessage ack;
                int drc = deserialize_message(inbuf, &ack);
                if (drc == 0 && ack.type == MSG_ACK) {
                    if (ack_out) {
                        *ack_out = ack;
                    }
                    printf("ACK from storage %s:%d -> payload='%s'\n",
                           target->ip, target->nm_port,
                           ack.payload);
                    fflush(stdout);
                    rc = 0;
                } else {
                    fprintf(stderr, "Unexpected response from storage %s:%d -> '%s'\n",
                            target->ip, target->nm_port, inbuf);
                }
                break;
            }
        } else if (r == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            perror("recv storage ack");
            break;
        }
    }

    close(sock);
    return rc;
}

static void handle_client_message(struct connection_ctx *ctx,
                                  const char *peer_ip,
                                  int peer_port,
                                  char *line) {
    int fd = ctx->fd;
    ProtocolMessage pm;
    int rc = deserialize_message(line, &pm);
    fprintf(stderr, "DEBUG[client]: raw line(%zu)='%s'\n", strlen(line), line);
    fprintf(stderr, "DEBUG[client]: deserialize rc=%d, payload_length=%d, payload='%s'\n",
            rc, pm.payload_length, pm.payload);
    if (rc != 0) {
        fprintf(stderr, "Malformed client message from %s:%d\n", peer_ip, peer_port);
        return;
    }

    if (pm.type == MSG_REGISTER && pm.sender == ROLE_CLIENT && pm.target == ROLE_NAME_SERVER) {
        if (ctx->registered) {
            fprintf(stderr, "Duplicate client REGISTER from %s:%d ignored\n", peer_ip, peer_port);
            return;
        }
        char username[MAX_USERNAME_LEN];
        if (parse_username_from_body(pm.payload, username, sizeof(username)) == 0) {
            printf("New client: username=%s, ip=%s, port=%d\n", username, peer_ip, peer_port);
            fflush(stdout);
            ProtocolMessage ack;
            memset(&ack, 0, sizeof(ack));
            ack.type = MSG_ACK;
            ack.sender = ROLE_NAME_SERVER;
            ack.target = ROLE_CLIENT;
            ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok;username=%s", username);
            if (ack.payload_length < 0) ack.payload_length = 0;
            char outbuf[MAX_MSG_SIZE];
            serialize_message(&ack, outbuf);
            if (send(fd, outbuf, strlen(outbuf), 0) < 0) {
                perror("send client ack");
            }
            ctx->registered = true;
            strncpy(ctx->client_username, username, sizeof(ctx->client_username) - 1);
            ctx->client_username[sizeof(ctx->client_username) - 1] = '\0';
        } else {
            fprintf(stderr, "Invalid client REGISTER payload from %s:%d -> '%s'\n",
                    peer_ip, peer_port, pm.payload ? pm.payload : "(null)");
        }
        return;
    }

    if (!ctx->registered) {
        fprintf(stderr, "Client from %s:%d sent message before REGISTER\n", peer_ip, peer_port);
        ProtocolMessage error;
        memset(&error, 0, sizeof(error));
        error.type = MSG_ERROR;
        error.sender = ROLE_NAME_SERVER;
        error.target = ROLE_CLIENT;
        error.payload_length = snprintf(error.payload, sizeof(error.payload), "status=fail;reason=not_registered");
        if (error.payload_length < 0) error.payload_length = 0;
        char outbuf[MAX_MSG_SIZE];
        serialize_message(&error, outbuf);
        if (send(fd, outbuf, strlen(outbuf), 0) < 0) {
            perror("send client not_registered");
        }
        return;
    }

    if (pm.type == MSG_REQUEST) {
        char cmd[64] = "";
        char filename[MAX_FILENAME_LEN] = "";
        char owner[MAX_USERNAME_LEN] = "";

        if (extract_payload_value(pm.payload, "cmd", cmd, sizeof(cmd)) != 0) {
            fprintf(stderr, "Client request missing cmd field from %s:%d\n", peer_ip, peer_port);
            return;
        }
        for (char *p = cmd; *p; ++p) {
            *p = (char)toupper((unsigned char)*p);
        }

        bool is_create = (strcmp(cmd, "CREATE") == 0);
        bool is_delete = (strcmp(cmd, "DELETE") == 0);

        if (!is_create && !is_delete) {
            fprintf(stderr, "Unsupported client command '%s' from %s:%d\n", cmd, peer_ip, peer_port);
            ProtocolMessage error;
            memset(&error, 0, sizeof(error));
            error.type = MSG_ERROR;
            error.sender = ROLE_NAME_SERVER;
            error.target = ROLE_CLIENT;
            error.payload_length = snprintf(error.payload, sizeof(error.payload), "status=fail;reason=unsupported_cmd;%s", cmd);
            if (error.payload_length < 0) error.payload_length = 0;
            char outbuf[MAX_MSG_SIZE];
            serialize_message(&error, outbuf);
            if (send(fd, outbuf, strlen(outbuf), 0) < 0) {
                perror("send client unsupported");
            }
            return;
        }
        extract_payload_value(pm.payload, "filename", filename, sizeof(filename));
        if (extract_payload_value(pm.payload, "owner", owner, sizeof(owner)) != 0) {
            /* Many clients send 'user=' instead of 'owner=' */
            extract_payload_value(pm.payload, "user", owner, sizeof(owner));
        }

        struct storage_server_entry target;
        ssize_t target_index = -1;
        if (!storage_select_round_robin(&target, &target_index)) {
            fprintf(stderr, "No storage servers available to handle client request\n");
            ProtocolMessage error;
            memset(&error, 0, sizeof(error));
            error.type = MSG_ERROR;
            error.sender = ROLE_NAME_SERVER;
            error.target = ROLE_CLIENT;
            error.payload_length = snprintf(error.payload, sizeof(error.payload), "status=fail;reason=no_storage_servers");
            if (error.payload_length < 0) error.payload_length = 0;
            char outbuf[MAX_MSG_SIZE];
            serialize_message(&error, outbuf);
            if (send(fd, outbuf, strlen(outbuf), 0) < 0) {
                perror("send client error");
            }
            return;
        }

        const char *owner_for_log = owner[0] ? owner : (ctx->client_username[0] ? ctx->client_username : "unknown");
        const char *filename_for_log = filename[0] ? filename : "unknown";

        printf("Requesting %s operation via storage NM endpoint %s:%d (client_port=%d) from user=%s, filename=%s\n",
               cmd,
               target.ip[0] ? target.ip : peer_ip,
               target.nm_port,
               target.client_port,
               owner_for_log,
               filename_for_log);
        fflush(stdout);

        fprintf(stderr, "Forwarding %s to storage %s:%d\n",
                cmd,
                target.ip[0] ? target.ip : peer_ip,
                target.nm_port);

        ProtocolMessage forward_pm;
        memset(&forward_pm, 0, sizeof(forward_pm));
        forward_pm.type = MSG_REQUEST;
        forward_pm.sender = ROLE_CLIENT;
        forward_pm.target = ROLE_STORAGE_SERVER;

        strncpy(forward_pm.payload, pm.payload, sizeof(forward_pm.payload) - 1);
        forward_pm.payload[sizeof(forward_pm.payload) - 1] = '\0';
        trim_trailing_whitespace(forward_pm.payload);
        forward_pm.payload_length = (int)strlen(forward_pm.payload);

        if (forward_pm.payload_length == 0) {
            fprintf(stderr, "Cannot forward CREATE: empty payload after trimming\n");
            return;
        }

        ProtocolMessage storage_ack;
        memset(&storage_ack, 0, sizeof(storage_ack));
        if (forward_request_to_storage(&target, &forward_pm, &storage_ack) != 0) {
            fprintf(stderr, "Failed to forward %s to storage server %s:%d\n", cmd, target.ip, target.nm_port);
        } else {
            ProtocolMessage client_ack;
            memset(&client_ack, 0, sizeof(client_ack));
            client_ack.type = MSG_ACK;
            client_ack.sender = ROLE_NAME_SERVER;
            client_ack.target = ROLE_CLIENT;

            const char *storage_payload = storage_ack.payload && storage_ack.payload[0]
                                          ? storage_ack.payload
                                          : "status=ok";
            client_ack.payload_length = snprintf(client_ack.payload,
                                                 sizeof(client_ack.payload),
                                                 "%s", storage_payload);
            if (client_ack.payload_length < 0) {
                client_ack.payload_length = 0;
                client_ack.payload[0] = '\0';
            }

            char client_ack_buf[MAX_MSG_SIZE];
            serialize_message(&client_ack, client_ack_buf);
            if (send(fd, client_ack_buf, strlen(client_ack_buf), 0) < 0) {
                perror("send client ack_from_storage");
            }
        }
        return;
    }

    fprintf(stderr, "Unhandled client message type from %s:%d\n", peer_ip, peer_port);
}

static void handle_storage_message(struct connection_ctx *ctx,
                                   char *line,
                                   const char *peer_ip,
                                   int peer_port) {
    ProtocolMessage pm;
    int rc = deserialize_message(line, &pm);
    fprintf(stderr, "DEBUG[storage]: raw line(%zu)='%s'\n", strlen(line), line);
    fprintf(stderr, "DEBUG[storage]: deserialize rc=%d, payload_length=%d, payload='%s'\n",
            rc, pm.payload_length, pm.payload);
    if (rc != 0) {
        fprintf(stderr, "Malformed storage message from %s:%d\n", peer_ip, peer_port);
        return;
    }

    if (pm.type == MSG_REGISTER && pm.sender == ROLE_STORAGE_SERVER && pm.target == ROLE_NAME_SERVER) {
        if (ctx->registered) {
            fprintf(stderr, "Storage server %s:%d attempted to re-register; ignoring\n", peer_ip, peer_port);
            return;
        }

        struct storage_server_entry info;
        memset(&info, 0, sizeof(info));
        if (handle_storage_registration_payload(&pm, peer_ip, peer_port, &info) == 0) {
            char resolved_ip[INET_ADDRSTRLEN] = "";
            if (peer_ip && *peer_ip) {
                strncpy(resolved_ip, peer_ip, sizeof(resolved_ip) - 1);
            } else {
                strncpy(resolved_ip, info.ip, sizeof(resolved_ip) - 1);
            }
            resolved_ip[sizeof(resolved_ip) - 1] = '\0';

            int resolved_nm_port = info.nm_port;
            if (resolved_nm_port <= 0) {
                resolved_nm_port = peer_port;
            }

            int resolved_client_port = info.client_port;
            if (resolved_client_port <= 0) {
                resolved_client_port = info.client_port;
            }

            ssize_t index = storage_register_entry(resolved_ip, resolved_nm_port, resolved_client_port);
            if (index < 0) {
                fprintf(stderr, "Failed to store storage server metadata for %s:%d (registry full)\n", peer_ip, peer_port);
                ProtocolMessage error;
                memset(&error, 0, sizeof(error));
                error.type = MSG_ERROR;
                error.sender = ROLE_NAME_SERVER;
                error.target = ROLE_STORAGE_SERVER;
                error.payload_length = snprintf(error.payload, sizeof(error.payload), "status=fail;reason=registry_full");
                if (error.payload_length < 0) error.payload_length = 0;
                char errbuf[MAX_MSG_SIZE];
                serialize_message(&error, errbuf);
                if (send(ctx->fd, errbuf, strlen(errbuf), 0) < 0) {
                    perror("send storage error");
                }
                return;
            }

            ctx->registered = true;
            memset(&ctx->storage_info, 0, sizeof(ctx->storage_info));
            strncpy(ctx->storage_info.ip, resolved_ip, sizeof(ctx->storage_info.ip) - 1);
            ctx->storage_info.ip[sizeof(ctx->storage_info.ip) - 1] = '\0';
            ctx->storage_info.nm_port = resolved_nm_port;
            ctx->storage_info.client_port = resolved_client_port;
            ctx->storage_info.active = true;
            ctx->storage_registry_index = index;

            ProtocolMessage ack;
            memset(&ack, 0, sizeof(ack));
            ack.type = MSG_ACK;
            ack.sender = ROLE_NAME_SERVER;
            ack.target = ROLE_STORAGE_SERVER;
            ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok");
            if (ack.payload_length < 0) ack.payload_length = 0;
            char outbuf[MAX_MSG_SIZE];
            serialize_message(&ack, outbuf);
            if (send(ctx->fd, outbuf, strlen(outbuf), 0) < 0) {
                perror("send storage ack");
            }
        }
        return;
    }

    if (!ctx->registered) {
        fprintf(stderr, "Storage server %s:%d sent message before REGISTER\n", peer_ip, peer_port);
        return;
    }

    fprintf(stderr, "Unhandled storage message type from %s:%d\n", peer_ip, peer_port);
}

static void *connection_thread(void *arg) {
    struct connection_ctx *ctx = (struct connection_ctx *)arg;
    if (!ctx) {
        pthread_exit(NULL);
    }

    int fd = ctx->fd;
    char peer_ip[INET6_ADDRSTRLEN] = {0};
    int peer_port = 0;
    peer_ip_port((struct sockaddr *)&ctx->peer_addr, peer_ip, sizeof(peer_ip), &peer_port);

    const size_t BUF_CAP = MAX_MSG_SIZE;
    char *buf = malloc(BUF_CAP);
    if (!buf) {
        perror("malloc");
        free_connection_ctx(ctx);
        pthread_exit(NULL);
    }
    size_t used = 0;

    while (1) {
        char tmp[1024];
        ssize_t r = recv(fd, tmp, sizeof(tmp), 0);
        if (r > 0) {
            if (used + (size_t)r >= BUF_CAP - 1) {
                used = 0;
            }
            memcpy(buf + used, tmp, (size_t)r);
            used += (size_t)r;
            buf[used] = '\0';

            char *line_start = buf;
            while (1) {
                char *nl = memchr(line_start, '\n', (buf + used) - line_start);
                if (!nl) break;
                size_t line_len = (size_t)(nl - line_start);
                char line[MAX_MSG_SIZE];
                if (line_len >= sizeof(line)) {
                    line_start = nl + 1;
                    continue;
                }
                memcpy(line, line_start, line_len);
                line[line_len] = '\0';

                if (ctx->type == CONN_CLIENT) {
                    handle_client_message(ctx, peer_ip, peer_port, line);
                } else {
                    handle_storage_message(ctx, line, peer_ip, peer_port);
                }

                line_start = nl + 1;
            }

            size_t remaining = (size_t)(buf + used - line_start);
            if (remaining > 0 && line_start != buf) {
                memmove(buf, line_start, remaining);
            }
            used = remaining;
            buf[used] = '\0';
        } else if (r == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            perror("recv");
            break;
        }
    }

    free(buf);
    free_connection_ctx(ctx);
    pthread_exit(NULL);
}

/* Public API */

int nm_network_init(const char *bind_ip, uint16_t client_port, uint16_t storage_port) {
    client_listen_fd = setup_listener(bind_ip, client_port, "client");
    if (client_listen_fd < 0) {
        nm_network_shutdown();
        return -1;
    }

    storage_listen_fd = setup_listener(bind_ip, storage_port, "storage");
    if (storage_listen_fd < 0) {
        nm_network_shutdown();
        return -1;
    }

    nm_running = 1;
    return 0;
}

int nm_network_run(void) {
    if (client_listen_fd < 0 && storage_listen_fd < 0) {
        fprintf(stderr, "listen sockets not initialized\n");
        return -1;
    }

    while (nm_running) {
        fd_set readfds;
        FD_ZERO(&readfds);
        int maxfd = -1;
        if (client_listen_fd >= 0) {
            FD_SET(client_listen_fd, &readfds);
            if (client_listen_fd > maxfd) maxfd = client_listen_fd;
        }
        if (storage_listen_fd >= 0) {
            FD_SET(storage_listen_fd, &readfds);
            if (storage_listen_fd > maxfd) maxfd = storage_listen_fd;
        }

        if (maxfd < 0) {
            break;
        }

        int ready = select(maxfd + 1, &readfds, NULL, NULL, NULL);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (!nm_running) break;
            perror("select");
            return -1;
        }

        if (client_listen_fd >= 0 && FD_ISSET(client_listen_fd, &readfds)) {
            struct connection_ctx *ctx = calloc(1, sizeof(*ctx));
            if (!ctx) {
                perror("calloc");
            } else {
                ctx->type = CONN_CLIENT;
                ctx->peer_addr_len = sizeof(ctx->peer_addr);
                ctx->fd = accept(client_listen_fd, (struct sockaddr *)&ctx->peer_addr, &ctx->peer_addr_len);
                if (ctx->fd < 0) {
                    free(ctx);
                    if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                        if (!nm_running) break;
                        perror("accept client");
                    }
                } else {
                    pthread_t tid;
                    pthread_attr_t attr;
                    pthread_attr_init(&attr);
                    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
                    int rc = pthread_create(&tid, &attr, connection_thread, ctx);
                    pthread_attr_destroy(&attr);
                    if (rc != 0) {
                        perror("pthread_create client");
                        free_connection_ctx(ctx);
                    }
                }
            }
        }

        if (storage_listen_fd >= 0 && FD_ISSET(storage_listen_fd, &readfds)) {
            struct connection_ctx *ctx = calloc(1, sizeof(*ctx));
            if (!ctx) {
                perror("calloc");
            } else {
                ctx->type = CONN_STORAGE_SERVER;
                ctx->peer_addr_len = sizeof(ctx->peer_addr);
                ctx->fd = accept(storage_listen_fd, (struct sockaddr *)&ctx->peer_addr, &ctx->peer_addr_len);
                if (ctx->fd < 0) {
                    free(ctx);
                    if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                        if (!nm_running) break;
                        perror("accept storage");
                    }
                } else {
                    pthread_t tid;
                    pthread_attr_t attr;
                    pthread_attr_init(&attr);
                    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
                    int rc = pthread_create(&tid, &attr, connection_thread, ctx);
                    pthread_attr_destroy(&attr);
                    if (rc != 0) {
                        perror("pthread_create storage");
                        free_connection_ctx(ctx);
                    }
                }
            }
        }
    }

    return 0;
}

void nm_network_shutdown(void) {
    nm_running = 0;
    safe_close_listen();
}
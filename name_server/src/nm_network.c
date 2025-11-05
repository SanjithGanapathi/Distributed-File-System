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

static int client_listen_fd = -1;
static int storage_listen_fd = -1;
static volatile sig_atomic_t nm_running = 0;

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

#define MAX_SS_FILES 256

static int handle_storage_registration_payload(const ProtocolMessage *pm,
                                               const char *peer_ip,
                                               int peer_port) {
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

    if (ss_ip[0] == '\0' || ss_nm_port < 0 || ss_client_port < 0) {
        fprintf(stderr, "Storage registration missing required fields (ip/nm_port/client_port)\n");
        return -1;
    }

    printf("Storage server registered from %s:%d -> ip=%s, nm_port=%d, client_port=%d, files=%d\n",
           peer_ip ? peer_ip : "?", peer_port, ss_ip, ss_nm_port, ss_client_port,
           expected_files >= 0 ? expected_files : (int)listed_files);
    for (size_t i = 0; i < listed_files; ++i) {
        printf("  file[%zu]=%s\n", i, file_names[i]);
    }
    if (expected_files >= 0 && expected_files != (int)listed_files) {
        printf("  (Warning: payload reported files=%d but listed %zu entries)\n",
               expected_files, listed_files);
    }
    fflush(stdout);

    return 0;
}

/* Per-connection thread routine */
static void *connection_thread(void *arg) {
    struct connection_ctx *ctx = (struct connection_ctx *)arg;
    if (!ctx) {
        pthread_exit(NULL);
    }

    int fd = ctx->fd;
    char peer_ip[INET6_ADDRSTRLEN] = {0};
    int peer_port = 0;
    peer_ip_port((struct sockaddr *)&ctx->peer_addr, peer_ip, sizeof(peer_ip), &peer_port);

    /* Buffer for assembling lines */
    const size_t BUF_CAP = MAX_MSG_SIZE;
    char *buf = malloc(BUF_CAP);
    if (!buf) {
        perror("malloc");
        free_connection_ctx(ctx);
        pthread_exit(NULL);
    }
    size_t used = 0;

    int seen_register = 0;
    char username[MAX_USERNAME_LEN];
    ssize_t r;

    /* Set a reasonable recv timeout to avoid indefinite blocking if desired.
     * Here we do not set socket timeouts, but we handle recv errors gracefully.
     */

    while (1) {
        char tmp[1024];
        r = recv(fd, tmp, sizeof(tmp), 0);
        if (r > 0) {
            /* append to buffer, but avoid overflow */
            if (used + (size_t)r >= BUF_CAP - 1) {
                /* message too large, reset buffer to avoid overflow */
                used = 0;
            }
            memcpy(buf + used, tmp, (size_t)r);
            used += (size_t)r;
            buf[used] = '\0';

            /* process complete lines delimited by '\\n' */
            char *line_start = buf;
            while (1) {
                char *nl = memchr(line_start, '\n', (buf + used) - line_start);
                if (!nl) break;
                size_t line_len = (size_t)(nl - line_start);
                /* make a null-terminated copy */
                char line[MAX_MSG_SIZE];
                if (line_len >= sizeof(line)) {
                    /* skip this overly large line */
                    line_start = nl + 1;
                    continue;
                }
                memcpy(line, line_start, line_len);
                line[line_len] = '\0';

                /* If we haven't yet processed a REGISTER from this client, expect it now */
                if (!seen_register) {
                    ProtocolMessage pm;
                    int rc = deserialize_message(line, &pm);
                    /* Debug: show raw line and deserialize results to help diagnose empty payloads */
                    fprintf(stderr, "DEBUG[%s]: raw line(%zu)='%s'\n",
                            ctx->type == CONN_CLIENT ? "client" : "storage",
                            strlen(line), line);
                    fprintf(stderr, "DEBUG[%s]: deserialize rc=%d, payload_length=%d, payload='%s'\n",
                            ctx->type == CONN_CLIENT ? "client" : "storage",
                            rc, pm.payload_length, pm.payload);
                    if (rc == 0) {
                        if (ctx->type == CONN_CLIENT) {
                            if (pm.type == MSG_REGISTER && pm.sender == ROLE_CLIENT && pm.target == ROLE_NAME_SERVER) {
                                /* extract username */
                                if (parse_username_from_body(pm.payload, username, sizeof(username)) == 0) {
                                    printf("New client: username=%s, ip=%s, port=%d\n", username, peer_ip, peer_port);
                                    fflush(stdout);
                                    /* Send immediate ACK to client confirming registration */
                                    ProtocolMessage ack;
                                    memset(&ack, 0, sizeof(ack));
                                    ack.type = MSG_ACK;
                                    ack.sender = ROLE_NAME_SERVER;
                                    ack.target = ROLE_CLIENT;
                                    ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok;username=%s", username);
                                    if (ack.payload_length < 0) ack.payload_length = 0;
                                    char outbuf[MAX_MSG_SIZE];
                                    serialize_message(&ack, outbuf);
                                    ssize_t s = send(fd, outbuf, strlen(outbuf), 0);
                                    if (s < 0) {
                                        perror("send ack");
                                    } else {
                                        fprintf(stderr, "Sent ACK to %s:%d\n", peer_ip, peer_port);
                                    }
                                    seen_register = 1;
                                } else {
                                    fprintf(stderr, "Invalid REGISTER payload from %s:%d -> payload: '%s'\n",
                                            peer_ip, peer_port, pm.payload ? pm.payload : "(null)");
                                }
                            } else {
                                fprintf(stderr, "Expected client REGISTER from %s:%d, got different message\n",
                                        peer_ip, peer_port);
                            }
                        } else {
                            if (pm.type == MSG_REGISTER && pm.sender == ROLE_STORAGE_SERVER && pm.target == ROLE_NAME_SERVER) {
                                if (handle_storage_registration_payload(&pm, peer_ip, peer_port) == 0) {
                                    ProtocolMessage ack;
                                    memset(&ack, 0, sizeof(ack));
                                    ack.type = MSG_ACK;
                                    ack.sender = ROLE_NAME_SERVER;
                                    ack.target = ROLE_STORAGE_SERVER;
                                    ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok");
                                    if (ack.payload_length < 0) ack.payload_length = 0;
                                    char outbuf[MAX_MSG_SIZE];
                                    serialize_message(&ack, outbuf);
                                    ssize_t s = send(fd, outbuf, strlen(outbuf), 0);
                                    if (s < 0) {
                                        perror("send ack");
                                    }
                                    seen_register = 1;
                                }
                            } else {
                                fprintf(stderr, "Expected storage REGISTER from %s:%d, got different message\n",
                                        peer_ip, peer_port);
                            }
                        }
                    } else {
                        /* Could not parse line as message; ignore */
                        fprintf(stderr, "Malformed message from %s:%d\n", peer_ip, peer_port);
                    }
                } else {
                    /* For this exercise, after REGISTER we simply continue reading until connection closes.
                     * We could parse and handle other messages here as needed.
                     */
                }

                /* advance to after newline */
                line_start = nl + 1;
            }

            /* Move any trailing partial data to beginning of buffer */
            size_t remaining = (size_t)(buf + used - line_start);
            if (remaining > 0 && line_start != buf) {
                memmove(buf, line_start, remaining);
            }
            used = remaining;
            buf[used] = '\0';
        } else if (r == 0) {
            /* connection closed by peer */
            break;
        } else {
            /* recv error */
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                /* nothing to read now, continue */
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
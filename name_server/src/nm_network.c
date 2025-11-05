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

static int listen_fd = -1;
static volatile sig_atomic_t nm_running = 0;

/* Helper: close listen socket (idempotent) */
static void safe_close_listen(void) {
    if (listen_fd >= 0) {
        close(listen_fd);
        listen_fd = -1;
    }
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

/* Structure passed to client thread */
struct client_ctx {
    int fd;
    struct sockaddr_storage peer_addr;
    socklen_t peer_addr_len;
};

/* Cleanly free client context */
static void free_client_ctx(struct client_ctx *ctx) {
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

/* Per-client thread routine */
static void *client_thread(void *arg) {
    struct client_ctx *ctx = (struct client_ctx *)arg;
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
        free_client_ctx(ctx);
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
                    fprintf(stderr, "DEBUG: raw line(%zu)='%s'\n", strlen(line), line);
                    fprintf(stderr, "DEBUG: deserialize rc=%d, payload_length=%d, payload='%s'\n", rc, pm.payload_length, pm.payload);
                    if (rc == 0) {
                        if (pm.type == MSG_REGISTER && pm.sender == ROLE_CLIENT && pm.target == ROLE_NAME_SERVER) {
                            /* extract username */
                            if (parse_username_from_body(pm.payload, username, sizeof(username)) == 0) {
                                printf("New client: username=%s, ip=%s, port=%d\n", username, peer_ip, peer_port);
                                fflush(stdout);
                                /* Send immediate ACK to client confirming registration */
                                {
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
                                        /* Optional debug */
                                        fprintf(stderr, "Sent ACK to %s:%d\n", peer_ip, peer_port);
                                    }
                                }
                                seen_register = 1;
                            } else {
                                /* Invalid REGISTER body, ignore but continue */
                                fprintf(stderr, "Invalid REGISTER payload from %s:%d -> payload: '%s'\n", peer_ip, peer_port,
                                        pm.payload ? pm.payload : "(null)");
                            }
                        } else {
                            /* Not a REGISTER, ignore */
                            fprintf(stderr, "Expected REGISTER from %s:%d, got different message\n", peer_ip, peer_port);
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
    free_client_ctx(ctx);
    pthread_exit(NULL);
}

/* Public API */

int nm_network_init(const char *bind_ip, uint16_t client_port) {
    struct sockaddr_in addr;
    int opt = 1;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return -1;
    }

    if (setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        perror("setsockopt");
        safe_close_listen();
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(client_port);

    /* If bind_ip is NULL or "0.0.0.0", listen on all interfaces.
     * Otherwise parse the supplied IPv4 address and bind to it.
     */
    if (!bind_ip || strcmp(bind_ip, "0.0.0.0") == 0) {
        addr.sin_addr.s_addr = INADDR_ANY;
    } else {
        if (inet_pton(AF_INET, bind_ip, &addr.sin_addr) != 1) {
            fprintf(stderr, "Invalid bind IP '%s'\n", bind_ip);
            safe_close_listen();
            return -1;
        }
    }

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        safe_close_listen();
        return -1;
    }

    if (listen(listen_fd, 16) < 0) {
        perror("listen");
        safe_close_listen();
        return -1;
    }

    nm_running = 1;
    return 0;
}

int nm_network_run(void) {
    if (listen_fd < 0) {
        fprintf(stderr, "listen socket not initialized\n");
        return -1;
    }

    while (nm_running) {
        struct client_ctx *ctx = calloc(1, sizeof(*ctx));
        if (!ctx) {
            perror("calloc");
            continue;
        }
        ctx->peer_addr_len = sizeof(ctx->peer_addr);
        ctx->fd = accept(listen_fd, (struct sockaddr *)&ctx->peer_addr, &ctx->peer_addr_len);
        if (ctx->fd < 0) {
            free(ctx);
            if (errno == EINTR) {
                /* interrupted by signal, check running flag */
                continue;
            }
            if (!nm_running) break;
            perror("accept");
            continue;
        }

        /* spawn detached thread */
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        int rc = pthread_create(&tid, &attr, client_thread, ctx);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            perror("pthread_create");
            /* cleanup */
            free_client_ctx(ctx);
            continue;
        }
        /* detached: resources reclaimed automatically when thread exits */
    }

    return 0;
}

void nm_network_shutdown(void) {
    nm_running = 0;
    safe_close_listen();
}
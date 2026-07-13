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
#include "../include/nm_internal.h"
#include "../include/nm_utils.h"
#include "../include/nm_client.h"
#include "../include/nm_storage.h"
#include "../include/nm_log.h"
#include "../include/nm_users.h"
#include "../include/nm_cache.h"
#include "../include/nm_heartbeat.h"
#include "../../common/include/protocol_common.h"

static int client_listen_fd = -1;
static int storage_listen_fd = -1;
static volatile sig_atomic_t nm_running = 0;

pthread_mutex_t g_file_table_lock = PTHREAD_MUTEX_INITIALIZER;
struct HashTable *g_file_table = NULL;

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
        nm_log_errno("socket", "%s listener", tag ? tag : "");
        perror("socket");
        return -1;
    }

    int opt = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        nm_log_errno("setsockopt", "%s listener", tag ? tag : "");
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
            nm_log_event(LOG_ERROR, "invalid bind ip tag=%s ip=%s", tag ? tag : "", bind_ip ? bind_ip : "");
            close(fd);
            return -1;
        }
    }

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "[%s] bind failed: ", tag);
        perror("");
        nm_log_errno("bind", "%s listener", tag ? tag : "");
        close(fd);
        return -1;
    }

    if (listen(fd, 16) < 0) {
        fprintf(stderr, "[%s] listen failed: ", tag);
        perror("");
        nm_log_errno("listen", "%s listener", tag ? tag : "");
        close(fd);
        return -1;
    }

    return fd;
}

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
                    nm_handle_client_message(ctx, peer_ip, peer_port, line);
                } else {
                    nm_handle_storage_message(ctx, line, peer_ip, peer_port);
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
            nm_log_errno("recv", "connection fd=%d", fd);
            break;
        }
    }

    free(buf);
    free_connection_ctx(ctx);
    pthread_exit(NULL);
}

/* Public API */

int nm_network_init(const char *bind_ip, uint16_t client_port, uint16_t storage_port) {
    nm_log_init(NULL);
    users_init();
    pthread_mutex_lock(&g_file_table_lock);
    if (!g_file_table) {
        g_file_table = ht_create(0);
        if (!g_file_table) {
            pthread_mutex_unlock(&g_file_table_lock);
            fprintf(stderr, "Failed to initialize file metadata table\n");
            nm_log_shutdown();
            return -1;
        }
    }
    pthread_mutex_unlock(&g_file_table_lock);

    nm_cache_init(64);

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

    /* feat: start background heartbeat after listeners are live */
    nm_heartbeat_start();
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
                        nm_log_errno("accept", "client listener");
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
                        nm_log_errno("accept", "storage listener");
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
    /* feat: stop heartbeat before closing sockets */
    nm_heartbeat_stop();
    safe_close_listen();
    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        ht_free(g_file_table);
        g_file_table = NULL;
    }
    pthread_mutex_unlock(&g_file_table_lock);
    nm_cache_shutdown();
    users_shutdown();
    nm_log_shutdown();
}
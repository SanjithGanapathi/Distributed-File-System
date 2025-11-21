#include "../include/nm_client.h"
#include "../include/nm_utils.h"
#include "../include/nm_storage.h"
#include "../include/hashtable.h"
#include "../include/nm_helpers.h"
#include "../include/nm_info.h"
#include "../include/nm_view.h"
#include "../include/nm_users.h"
#include "../include/nm_log.h"
#include "../include/nm_cache.h"
#include "../../common/include/net_common.h"

static int tcp_connect_simple(const char *ip, int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1) { close(fd); return -1; }
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { close(fd); return -1; }
    return fd;
}

static int send_all_fd(int fd, const char *data, size_t len) {
    size_t off = 0; while (off < len) { ssize_t n = send(fd, data + off, len - off, 0); if (n <= 0) return -1; off += (size_t)n; } return 0;
}

static int send_line_fd(int fd, const char *line) {
    if (!line) return -1; size_t len = strlen(line);
    if (send_all_fd(fd, line, len) != 0) return -1; char nl = '\n'; return send_all_fd(fd, &nl, 1);
}

static int recv_line_fd(int fd, char *buf, size_t cap) {
    if (!buf || cap == 0) return -1; size_t i = 0; for (;;) { char c; ssize_t r = recv(fd, &c, 1, 0); if (r < 0) return -1; if (r == 0) { if (i == 0) return 0; break; } if (c == '\n') break; if (i + 1 < cap) buf[i++] = c; } if (i > 0 && buf[i-1] == '\r') i--; buf[i] = '\0'; return (int)i;
}

static int send_data_chunk(int client_fd, const char *data, size_t len) {
    ProtocolMessage out; memset(&out, 0, sizeof(out));
    out.type = MSG_DATA; out.sender = ROLE_NAME_SERVER; out.target = ROLE_CLIENT;
    size_t off = 0; while (off < len) {
        size_t chunk = len - off; if (chunk >= (size_t)MAX_PAYLOAD_SIZE) chunk = (size_t)MAX_PAYLOAD_SIZE - 1;
        memcpy(out.payload, data + off, chunk); out.payload[chunk] = '\0'; out.payload_length = (int)chunk;
        if (send_message(client_fd, &out) != 0) return -1; off += chunk;
    }
    return 0;
}

static int fetch_script_to_tmp(const char *ip, int client_port, const char *filename, char *out_path, size_t out_len, size_t max_bytes, char *errbuf, size_t errcap) {
    int s = tcp_connect_simple(ip, client_port); if (s < 0) { if (errbuf && errcap) snprintf(errbuf, errcap, "storage_unreachable"); return -1; }
    char line[2048]; char cmd[512]; snprintf(cmd, sizeof(cmd), "READ %s", filename);
    if (send_line_fd(s, cmd) != 0) { close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "storage_send_fail"); return -1; }
    int r = recv_line_fd(s, line, sizeof(line)); if (r <= 0) { close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "storage_empty"); return -1; }
    if (strcmp(line, "OK") != 0) { close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "%s", line); return -1; }
    char tmpl[] = "/tmp/nm_exec_XXXXXX"; int fd = mkstemp(tmpl); if (fd < 0) { close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "tempfile_fail"); return -1; }
    size_t total = 0; for (;;) {
        int rr = recv_line_fd(s, line, sizeof(line)); if (rr <= 0) { close(fd); unlink(tmpl); close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "storage_read_fail"); return -1; }
        if (strcmp(line, "DONE") == 0) break;
        size_t L = strlen(line); if (total + L + 1 > max_bytes) { close(fd); unlink(tmpl); close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "file_too_large"); return -1; }
        if (write(fd, line, L) != (ssize_t)L) { close(fd); unlink(tmpl); close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "write_fail"); return -1; }
        if (write(fd, "\n", 1) != 1) { close(fd); unlink(tmpl); close(s); if (errbuf && errcap) snprintf(errbuf, errcap, "write_fail"); return -1; }
        total += L + 1;
    }
    fchmod(fd, 0700); close(fd); close(s);
    strncpy(out_path, tmpl, out_len - 1); out_path[out_len - 1] = '\0';
    return 0;
}

static int run_bash_and_stream(int client_fd, const char *path, int *exit_code_out) {
    int pfd[2]; if (pipe(pfd) != 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO); dup2(pfd[1], STDERR_FILENO);
        close(pfd[0]); close(pfd[1]);
        execl("/bin/bash", "bash", path, (char*)NULL);
        _exit(127);
    }
    close(pfd[1]);
    char buf[4096]; size_t used = 0;
    for (;;) {
        ssize_t n = read(pfd[0], buf + used, sizeof(buf) - used);
        if (n > 0) {
            used += (size_t)n; size_t start = 0;
            for (size_t i = 0; i < used; ++i) {
                if (buf[i] == '\n') {
                    if (send_data_chunk(client_fd, buf + start, i - start) != 0) { close(pfd[0]); return -1; }
                    start = i + 1;
                }
            }
            if (start > 0) {
                memmove(buf, buf + start, used - start); used -= start;
            }
            if (used == sizeof(buf)) {
                if (send_data_chunk(client_fd, buf, used) != 0) { close(pfd[0]); return -1; }
                used = 0;
            }
            continue;
        }
        if (n == 0) break;
        if (errno == EINTR) continue; else break;
    }
    if (used > 0) {
        if (send_data_chunk(client_fd, buf, used) != 0) { close(pfd[0]); return -1; }
    }
    close(pfd[0]);
    int status = 0; int code = 0; if (waitpid(pid, &status, 0) > 0) { if (WIFEXITED(status)) code = WEXITSTATUS(status); else if (WIFSIGNALED(status)) code = 128 + WTERMSIG(status); }
    if (exit_code_out) *exit_code_out = code;
    return 0;
}
static bool file_metadata_exists(const char *filename) {
    if (!filename || !*filename) {
        return false;
    }
    bool exists = false;
    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        exists = (ht_get(g_file_table, filename) != NULL);
    }
    pthread_mutex_unlock(&g_file_table_lock);
    return exists;
}

static void forward_acl_update_to_storage(const char *filename,
                                          const char *target_user,
                                          int perm_level,
                                          bool is_remove) {
    if (!filename || !*filename || !target_user || !*target_user) return;
    char ss_ip[INET_ADDRSTRLEN] = "";
    int ss_nm_port = -1;
    int ss_client_port = -1;

    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        struct FileMetadata *meta = ht_get(g_file_table, filename);
        if (meta && meta->storage_server_ip && meta->storage_server_ip[0]) {
            strncpy(ss_ip, meta->storage_server_ip, sizeof(ss_ip) - 1);
            ss_ip[sizeof(ss_ip) - 1] = '\0';
            ss_nm_port = meta->ss_ns_port;
            ss_client_port = meta->ss_client_port;
        }
    }
    pthread_mutex_unlock(&g_file_table_lock);

    if (!ss_ip[0] || ss_nm_port <= 0) {
        nm_log_event(LOG_ERROR, "acl sync skipped file=%s reason=no_storage_mapping", filename);
        return;
    }

    struct storage_server_entry target;
    memset(&target, 0, sizeof(target));
    strncpy(target.ip, ss_ip, sizeof(target.ip) - 1);
    target.ip[sizeof(target.ip) - 1] = '\0';
    target.nm_port = ss_nm_port;
    target.client_port = ss_client_port;

    ProtocolMessage req;
    memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST;
    req.sender = ROLE_NAME_SERVER;
    req.target = ROLE_STORAGE_SERVER;

    if (is_remove) {
        req.payload_length = snprintf(req.payload, sizeof(req.payload),
                                      "cmd=ACLREMOVE;filename=%s;user=%s",
                                      filename, target_user);
    } else {
        req.payload_length = snprintf(req.payload, sizeof(req.payload),
                                      "cmd=ACLUPDATE;filename=%s;user=%s;perm=%d",
                                      filename, target_user, perm_level);
    }
    if (req.payload_length < 0) req.payload_length = 0;

    ProtocolMessage resp;
    memset(&resp, 0, sizeof(resp));
    int rc = storage_forward_request(&target, &req, &resp);
    if (rc != 0 || resp.type != MSG_ACK) {
        nm_log_event(LOG_ERROR, "acl sync_failed file=%s user=%s rc=%d", filename, target_user, rc);
    } else {
        nm_log_event(LOG_CLIENT_REQUEST, "acl sync_ok file=%s user=%s", filename, target_user);
    }
}

/* Returns 1 if user is creator or has required permission level, 0 otherwise. */
static int has_required_permission(const char *filename,
                                   const char *username,
                                   int required_level) {
    if (!filename || !*filename || !username || !*username) return 0;
    int cache_allowed = 0;
    if (nm_cache_check_permission(filename, username, required_level, &cache_allowed) == 0 && cache_allowed) {
        return 1;
    }
    int allowed = 0;
    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        struct FileMetadata *meta = ht_get(g_file_table, filename);
        if (meta) {
            const char *creator = meta->creator_username ? meta->creator_username : "";
            if (!creator[0]) {
                allowed = 1;
            } else if (creator[0] && strcmp(creator, username) == 0) {
                allowed = 1;
            } else {
                int p = permissions_get(meta, username);
                if (p >= required_level) allowed = 1;
                nm_log_event(allowed ? LOG_CLIENT_REQUEST : LOG_ERROR,
                             "acl_check file=%s user=%s required=%d have=%d allowed=%d",
                             filename, username, required_level, p, allowed);
            }
        }
    }
    pthread_mutex_unlock(&g_file_table_lock);
    return allowed;
}

static int parse_acl_command(const char *payload,
                             char *op_out, size_t op_out_len,
                             int *perm_out,
                             char *filename_out, size_t filename_out_len,
                             char *user_out, size_t user_out_len) {
    if (!payload || !op_out || !filename_out || !user_out || !perm_out) return -1;
    char buf[MAX_PAYLOAD_SIZE];
    strncpy(buf, payload, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    trim_trailing_whitespace(buf);

    char *saveptr = NULL;
    char *t1 = strtok_r(buf, " \t\r\n", &saveptr);
    if (!t1) return -1;
    for (char *p = t1; *p; ++p) *p = (char)toupper((unsigned char)*p);

    if (strcmp(t1, "ADDACCESS") == 0) {
        char *flag = strtok_r(NULL, " \t\r\n", &saveptr);
        char *fname = strtok_r(NULL, " \t\r\n", &saveptr);
        char *uname = strtok_r(NULL, " \t\r\n", &saveptr);
        if (!flag || !fname || !uname) return -1;
        if (strcmp(flag, "-R") == 0) {
            *perm_out = 1;
        } else if (strcmp(flag, "-W") == 0) {
            *perm_out = 2;
        } else {
            return -2;
        }
        strncpy(op_out, "ADDACCESS", op_out_len - 1); op_out[op_out_len - 1] = '\0';
        strncpy(filename_out, fname, filename_out_len - 1); filename_out[filename_out_len - 1] = '\0';
        strncpy(user_out, uname, user_out_len - 1); user_out[user_out_len - 1] = '\0';
        return 0;
    } else if (strcmp(t1, "REMACCESS") == 0) {
        char *fname = strtok_r(NULL, " \t\r\n", &saveptr);
        char *uname = strtok_r(NULL, " \t\r\n", &saveptr);
        if (!fname || !uname) return -1;
        *perm_out = 0;
        strncpy(op_out, "REMACCESS", op_out_len - 1); op_out[op_out_len - 1] = '\0';
        strncpy(filename_out, fname, filename_out_len - 1); filename_out[filename_out_len - 1] = '\0';
        strncpy(user_out, uname, user_out_len - 1); user_out[user_out_len - 1] = '\0';
        return 0;
    }
    return -1;
}

static int record_file_metadata(const char *filename,
                                const char *storage_ip,
                                int storage_nm_port,
                                int storage_client_port,
                                const char *owner_username) {
    if (!filename || !*filename || !storage_ip || !*storage_ip) {
        return -1;
    }

    int rc = 0;
    pthread_mutex_lock(&g_file_table_lock);
    if (!g_file_table) {
        g_file_table = ht_create(0);
        if (!g_file_table) {
            rc = -1;
            goto out;
        }
    }

    if (ht_get(g_file_table, filename) != NULL) {
        rc = 1; /* duplicate */
        goto out;
    }

    struct FileMetadata *meta = ht_insert(g_file_table, filename);
    if (!meta) {
        rc = -1;
        goto out;
    }

    char *ip_copy = strdup(storage_ip);
    if (!ip_copy) {
        ht_delete(g_file_table, filename);
        rc = -1;
        goto out;
    }

    if (meta->storage_server_ip) {
        free(meta->storage_server_ip);
    }
    meta->storage_server_ip = ip_copy;
    meta->ss_ns_port = storage_nm_port;
    meta->ss_client_port = storage_client_port;
    meta->time_of_creation = time(NULL);
    meta->last_edit_time = meta->time_of_creation;

    if (meta->creator_username) {
        free(meta->creator_username);
        meta->creator_username = NULL;
    }

    if (owner_username && *owner_username) {
        meta->creator_username = strdup(owner_username);
        if (!meta->creator_username) {
            ht_delete(g_file_table, filename);
            rc = -1;
            goto out;
        }
        if (!permissions_set(meta, owner_username, FILE_PERMISSION_OWNER)) {
            ht_delete(g_file_table, filename);
            rc = -1;
            goto out;
        }
    }

    rc = 0;

out:
    pthread_mutex_unlock(&g_file_table_lock);
    if (rc == 0) {
        nm_cache_invalidate(filename);
    }
    return rc;
}

static int remove_file_metadata_entry(const char *filename) {
    if (!filename || !*filename) {
        return 0;
    }
    int removed = 0;
    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        removed = ht_delete(g_file_table, filename);
    }
    pthread_mutex_unlock(&g_file_table_lock);
    if (removed) {
        nm_cache_invalidate(filename);
    }
    return removed;
}

static int parse_username_from_body(const char *body, char *out, size_t max_out_len) {
    if (!body || !out) return -1;
    const char *p = strstr(body, "username=");
    if (!p) {
        p = strstr(body, "user=");
        if (!p) return -1;
        p += strlen("user=");
    } else {
        p += strlen("username=");
    }
    size_t i = 0;
    while (*p && *p != '&' && *p != ';' && *p != '\n' && *p != '\r' && i + 1 < max_out_len) {
        out[i++] = *p++;
    }
    if (i == 0) return -1;
    out[i] = '\0';
    return 0;
}

void nm_handle_client_message(struct connection_ctx *ctx,
                              const char *peer_ip,
                              int peer_port,
                              char *line) {
    if (!ctx || !line) return;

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
    nm_log_packet(LOG_CLIENT_REQUEST, "in", &pm);

    if (pm.type == MSG_REGISTER && pm.sender == ROLE_CLIENT && pm.target == ROLE_NAME_SERVER) {
        if (ctx->registered) {
            fprintf(stderr, "Duplicate client REGISTER from %s:%d ignored\n", peer_ip, peer_port);
            return;
        }
        char username[MAX_USERNAME_LEN];
        if (parse_username_from_body(pm.payload, username, sizeof(username)) == 0) {
            printf("New client: username=%s, ip=%s, port=%d\n", username, peer_ip, peer_port);
            nm_log_event(LOG_CLIENT_REGISTER, "username=%s ip=%s port=%d", username, peer_ip, peer_port);
            fflush(stdout);
            char ack_payload[MAX_PAYLOAD_SIZE];
            snprintf(ack_payload, sizeof(ack_payload), "status=ok;username=%s", username);
            send_client_ack(fd, ack_payload);
            ctx->registered = true;
            strncpy(ctx->client_username, username, sizeof(ctx->client_username) - 1);
            ctx->client_username[sizeof(ctx->client_username) - 1] = '\0';
            /* Add to user registry */
            (void)users_add(username);
        } else {
            fprintf(stderr, "Invalid client REGISTER payload from %s:%d -> '%s'\n",
                    peer_ip, peer_port, pm.payload ? pm.payload : "(null)");
            nm_log_event(LOG_ERROR, "invalid client REGISTER ip=%s port=%d payload='%s'", peer_ip, peer_port, pm.payload ? pm.payload : "");
        }
        return;
    }

    if (!ctx->registered) {
        fprintf(stderr, "Client from %s:%d sent message before REGISTER\n", peer_ip, peer_port);
        nm_log_event(LOG_ERROR, "not_registered ip=%s port=%d", peer_ip, peer_port);
        send_client_error(fd, "not_registered", NULL);
        return;
    }

    if (pm.type == MSG_REQUEST) {
        char cmd[64] = "";
        char filename[MAX_FILENAME_LEN] = "";
        char owner[MAX_USERNAME_LEN] = "";

        if (extract_payload_value(pm.payload, "cmd", cmd, sizeof(cmd)) != 0) {
            /* Try INFO plain-text first: "INFO <filename>" */
            int info_rc = nm_try_handle_info_plain(ctx, fd, peer_ip, peer_port, pm.payload);
            if (info_rc != 0) {
                /* handled (1) or parse error (-1) both return immediately */
                return;
            }

            /* Try LIST plain-text: "LIST" */
            int list_rc = nm_try_handle_list_plain(ctx, fd, peer_ip, peer_port, pm.payload);
            if (list_rc != 0) {
                return;
            }

            /* Try VIEW plain-text: "VIEW [-a] [-l]" */
            int view_rc = nm_try_handle_view_plain(ctx, fd, peer_ip, peer_port, pm.payload);
            if (view_rc != 0) {
                return;
            }

            /* Try ACL-style commands: ADDACCESS / REMACCESS (plain-text) */
            char op[16] = ""; int acl_perm = 0;
            char acl_file[MAX_FILENAME_LEN] = "";
            char acl_user[MAX_USERNAME_LEN] = "";
            int acl_rc = parse_acl_command(pm.payload, op, sizeof(op), &acl_perm,
                                           acl_file, sizeof(acl_file),
                                           acl_user, sizeof(acl_user));
            if (acl_rc == 0) {
                /* Validate file exists */
                pthread_mutex_lock(&g_file_table_lock);
                if (!g_file_table) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    nm_log_event(LOG_ERROR, "acl file_not_found op=%s file=%s actor=%s user=%s", op, acl_file, ctx->client_username, acl_user);
                    send_client_error(fd, "file_not_found", NULL);
                    return;
                }
                struct FileMetadata *meta = ht_get(g_file_table, acl_file);
                if (!meta) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    nm_log_event(LOG_ERROR, "acl file_not_found op=%s file=%s actor=%s user=%s", op, acl_file, ctx->client_username, acl_user);
                    send_client_error(fd, "file_not_found", NULL);
                    return;
                }
                const char *creator = meta->creator_username ? meta->creator_username : "";
                const char *actor = ctx->client_username;
                if (!actor || !*actor || strcmp(actor, creator) != 0) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    nm_log_event(LOG_ERROR, "acl not_creator op=%s file=%s actor=%s user=%s", op, acl_file, actor ? actor : "", acl_user);
                    send_client_error(fd, "not_creator", NULL);
                    return;
                }

                int ok = 1;
                int touched_acl = 0;
                if (strcmp(op, "ADDACCESS") == 0) {
                    /* Do not reduce owner's permission; if target is creator, keep owner */
                    if (creator[0] && strcmp(acl_user, creator) == 0) {
                        /* no-op, still ack */
                    } else {
                        ok = permissions_set(meta, acl_user, acl_perm);
                    }
                    meta->last_edit_time = time(NULL);
                    touched_acl = 1;
                } else if (strcmp(op, "REMACCESS") == 0) {
                    if (creator[0] && strcmp(acl_user, creator) == 0) {
                        pthread_mutex_unlock(&g_file_table_lock);
                        nm_log_event(LOG_ERROR, "acl cannot_remove_creator file=%s actor=%s", acl_file, actor ? actor : "");
                        send_client_error(fd, "cannot_remove_creator", NULL);
                        return;
                    }
                    (void)permissions_remove(meta, acl_user); /* ok even if not present */
                    meta->last_edit_time = time(NULL);
                    touched_acl = 1;
                }
                pthread_mutex_unlock(&g_file_table_lock);

                if (!ok) {
                    nm_log_event(LOG_ERROR, "acl update_failed op=%s file=%s user=%s", op, acl_file, acl_user);
                    send_client_error(fd, "acl_update_failed", NULL);
                    return;
                }

                if (touched_acl) {
                    nm_cache_update_acl(acl_file);
                    if (strcmp(op, "REMACCESS") == 0) {
                        forward_acl_update_to_storage(acl_file, acl_user, 0, true);
                    } else {
                        forward_acl_update_to_storage(acl_file, acl_user, acl_perm, false);
                    }
                }

                char ack_payload[256];
                snprintf(ack_payload, sizeof(ack_payload),
                         "status=ok;op=%s;filename=%s;user=%s",
                         op, acl_file, acl_user);
                nm_log_event(LOG_CLIENT_RESPONSE, "acl ok op=%s file=%s user=%s actor=%s", op, acl_file, acl_user, actor ? actor : "");
                send_client_ack(fd, ack_payload);
                return;
            } else if (acl_rc == -2) {
                nm_log_event(LOG_ERROR, "acl invalid_flag payload='%s'", pm.payload ? pm.payload : "");
                send_client_error(fd, "invalid_flag", NULL);
                return;
            }
            fprintf(stderr, "Client request missing cmd field from %s:%d\n", peer_ip, peer_port);
            return;
        }
        for (char *p = cmd; *p; ++p) {
            *p = (char)toupper((unsigned char)*p);
        }

        bool is_create = (strcmp(cmd, "CREATE") == 0);
        bool is_delete = (strcmp(cmd, "DELETE") == 0);
        bool is_write  = (strcmp(cmd, "WRITE")  == 0);
        bool is_undo   = (strcmp(cmd, "UNDO")   == 0);
        bool is_read   = (strcmp(cmd, "READ")   == 0);
        bool is_stream = (strcmp(cmd, "STREAM") == 0);
        bool is_info   = (strcmp(cmd, "INFO")   == 0);
        bool is_list   = (strcmp(cmd, "LIST")   == 0);
        bool is_addacc = (strcmp(cmd, "ADDACCESS") == 0);
        bool is_remacc = (strcmp(cmd, "REMACCESS") == 0);
        bool is_view   = (strcmp(cmd, "VIEW")   == 0);

        if (!is_create && !is_delete && !is_write && !is_undo && !is_read && !is_stream && !is_info && !is_list && !is_addacc && !is_remacc && !is_view && strcmp(cmd, "EXEC") != 0) {
            fprintf(stderr, "Unsupported client command '%s' from %s:%d\n", cmd, peer_ip, peer_port);
            nm_log_event(LOG_ERROR, "unsupported_cmd cmd=%s ip=%s port=%d", cmd, peer_ip, peer_port);
            char extra[128];
            snprintf(extra, sizeof(extra), "cmd=%s", cmd);
            send_client_error(fd, "unsupported_cmd", extra);
            return;
        }

        extract_payload_value(pm.payload, "filename", filename, sizeof(filename));
        if (extract_payload_value(pm.payload, "owner", owner, sizeof(owner)) != 0) {
            /* Many clients send 'user=' instead of 'owner=' */
            extract_payload_value(pm.payload, "user", owner, sizeof(owner));
        }

        if (is_exec) {
            if (!filename[0]) { send_client_error(fd, "missing_filename", NULL); return; }
            char ss_ip[INET_ADDRSTRLEN] = ""; int ss_port = -1;
            if (resolve_file_storage_server(filename, ss_ip, sizeof(ss_ip), &ss_port) != 0) { char extra[256]; snprintf(extra, sizeof(extra), "filename=%s", filename); send_client_error(fd, "file_not_found", extra); return; }
            const char *actor = ctx->client_username; if (!has_required_permission(filename, actor, 1)) { char extra[256]; snprintf(extra, sizeof(extra), "op=EXEC;filename=%s;user=%s", filename, actor ? actor : ""); send_client_error(fd, "permission_denied", extra); return; }
            char tmp[128]; char err[128]; if (fetch_script_to_tmp(ss_ip, ss_port, filename, tmp, sizeof(tmp), 1024 * 1024, err, sizeof(err)) != 0) { send_client_error(fd, err[0] ? err : "exec_fetch_fail", NULL); return; }
            int exit_code = 0; (void)run_bash_and_stream(fd, tmp, &exit_code); unlink(tmp);
            ProtocolMessage stop; memset(&stop, 0, sizeof(stop)); stop.type = MSG_ACK; stop.sender = ROLE_NAME_SERVER; stop.target = ROLE_CLIENT; stop.payload_length = snprintf(stop.payload, sizeof(stop.payload), "cmd=EXEC_STOP;exit=%d", exit_code); if (stop.payload_length < 0) { stop.payload_length = 0; stop.payload[0] = '\0'; }
            (void)send_message(fd, &stop);
            return;
        }

        if (is_info) {
            if (!filename[0]) {
                send_client_error(fd, "missing_filename", NULL);
                return;
            }
            (void)nm_handle_info(ctx, fd, peer_ip, peer_port, filename);
            return;
        }

        /* EXEC */
        if (strcmp(cmd, "EXEC") == 0) {
            if (!filename[0]) { send_client_error(fd, "missing_filename", NULL); return; }
            char ss_ip[INET_ADDRSTRLEN] = "";
            int ss_client_port = -1;
            int ss_nm_port = -1;
            if (nm_cache_resolve(filename, ss_ip, sizeof(ss_ip), &ss_client_port, &ss_nm_port) != 0) {
                char extra[256]; snprintf(extra, sizeof(extra), "filename=%s", filename);
                send_client_error(fd, "file_not_found", extra); return;
            }
            const char *actor = ctx->client_username;
            if (!has_required_permission(filename, actor, 1)) {
                char extra[256]; snprintf(extra, sizeof(extra), "op=EXEC;filename=%s;user=%s", filename, actor ? actor : "");
                send_client_error(fd, "permission_denied", extra); return;
            }

            sock_t ss;
            if (tcp_connect(ss_ip, (uint16_t)ss_client_port, &ss) != 0) {
                char extra[256]; snprintf(extra, sizeof(extra), "ip=%s;port=%d", ss_ip, ss_client_port);
                send_client_error(fd, "storage_unreachable", extra); return;
            }
            if (actor && actor[0]) {
                char userline[512]; snprintf(userline, sizeof(userline), "USER %s", actor);
                if (send_line(ss, userline) != 0) { net_close(ss); send_client_error(fd, "storage_error", NULL); return; }
                char user_ack[256]; int ur = recv_line(ss, user_ack, sizeof(user_ack));
                if (ur <= 0 || strcmp(user_ack, "OK") != 0) {
                    net_close(ss);
                    send_client_error(fd, "storage_error", "user_handshake_failed");
                    return;
                }
            }
            char reqline[512]; snprintf(reqline, sizeof(reqline), "READ %s", filename);
            if (send_line(ss, reqline) != 0) { net_close(ss); send_client_error(fd, "storage_error", NULL); return; }
            char ackline[1024]; int rr = recv_line(ss, ackline, sizeof(ackline));
            if (rr <= 0) { net_close(ss); send_client_error(fd, "storage_error", NULL); return; }
            if (strcmp(ackline, "OK") != 0) { net_close(ss); send_client_error(fd, "storage_error", ackline); return; }

            char *script = NULL; size_t slen = 0, scap = 0;
            for (;;) {
                char linebuf[4096];
                int lr = recv_line(ss, linebuf, sizeof(linebuf));
                if (lr <= 0) { free(script); net_close(ss); send_client_error(fd, "storage_error", NULL); return; }
                if (strcmp(linebuf, "DONE") == 0) break;
                size_t L = (size_t)strlen(linebuf);
                if (slen + L + 1 > scap) {
                    size_t nc = scap ? scap * 2 : 8192;
                    while (nc < slen + L + 1) nc *= 2;
                    char *nb = (char*)realloc(script, nc);
                    if (!nb) { free(script); net_close(ss); send_client_error(fd, "no_memory", NULL); return; }
                    script = nb; scap = nc;
                }
                memcpy(script + slen, linebuf, L);
                slen += L;
                script[slen] = '\0';
            }
            net_close(ss);

            char tmpname[] = "/tmp/nm_exec_XXXXXX";
            int tfd = mkstemp(tmpname);
            if (tfd < 0) { free(script); send_client_error(fd, "exec_prepare_failed", NULL); return; }
            ssize_t off = 0; ssize_t tot = (ssize_t)slen;
            while (off < tot) {
                ssize_t w = write(tfd, script + off, (size_t)(tot - off));
                if (w <= 0) { close(tfd); unlink(tmpname); free(script); send_client_error(fd, "exec_write_failed", NULL); return; }
                off += w;
            }
            fsync(tfd);
            close(tfd);

            char cmdline[1024];
            snprintf(cmdline, sizeof(cmdline), "bash %s 2>&1", tmpname);
            FILE *pp = popen(cmdline, "r");
            if (!pp) { unlink(tmpname); free(script); send_client_error(fd, "exec_failed", NULL); return; }
            char outbuf[4096];
            for (;;) {
                if (!fgets(outbuf, sizeof(outbuf), pp)) break;
                size_t len = strlen(outbuf);
                while (len > 0 && (outbuf[len-1] == '\n' || outbuf[len-1] == '\r')) { outbuf[--len] = '\0'; }
                size_t pos = 0;
                while (pos < len) {
                    ProtocolMessage out; memset(&out, 0, sizeof(out));
                    out.type = MSG_DATA; out.sender = ROLE_NAME_SERVER; out.target = ROLE_CLIENT;
                    size_t room = sizeof(out.payload) - 1;
                    size_t chunk = (len - pos) < room ? (len - pos) : room;
                    memcpy(out.payload, outbuf + pos, chunk);
                    out.payload[chunk] = '\0';
                    out.payload_length = (int)chunk;
                    send_message(fd, &out);
                    pos += chunk;
                }
                if (len == 0) {
                    ProtocolMessage out; memset(&out, 0, sizeof(out));
                    out.type = MSG_DATA; out.sender = ROLE_NAME_SERVER; out.target = ROLE_CLIENT;
                    out.payload[0] = '\0'; out.payload_length = 0;
                    send_message(fd, &out);
                }
            }
            pclose(pp);
            unlink(tmpname);
            free(script);

            ProtocolMessage stop; memset(&stop, 0, sizeof(stop));
            stop.type = MSG_ACK; stop.sender = ROLE_NAME_SERVER; stop.target = ROLE_CLIENT;
            stop.payload_length = snprintf(stop.payload, sizeof(stop.payload), "cmd=EXEC_STOP");
            if (stop.payload_length < 0) { stop.payload_length = 0; stop.payload[0] = '\0'; }
            send_message(fd, &stop);
            return;
        }

        if (is_list) {
            (void)nm_handle_list(ctx, fd, peer_ip, peer_port);
            return;
        }

        if (is_view) {
            char flags[64] = "";
            int list_all = 0, long_list = 0;
            if (extract_payload_value(pm.payload, "flags", flags, sizeof(flags)) == 0) {
                for (char *p = flags; *p; ++p) {
                    char c = (char)toupper((unsigned char)*p);
                    if (c == 'A') list_all = 1;
                    else if (c == 'L') long_list = 1;
                }
            }
            (void)nm_handle_view(ctx, fd, peer_ip, peer_port, list_all, long_list);
            return;
        }

        /* Key-value ACL commands: ADDACCESS / REMACCESS */
        if (is_addacc || is_remacc) {
            char target_user[MAX_USERNAME_LEN] = "";
            /* Target user is in 'target=' field */
            extract_payload_value(pm.payload, "target", target_user, sizeof(target_user));
            if (!target_user[0]) {
                /* Fallback: try 'user=' if 'target=' not present */
                extract_payload_value(pm.payload, "user", target_user, sizeof(target_user));
            }
            if (!target_user[0]) {
                extract_payload_value(pm.payload, "username", target_user, sizeof(target_user));
            }

            if (!filename[0]) {
                nm_log_event(LOG_ERROR, "acl missing_filename cmd=%s actor=%s", cmd, ctx->client_username);
                send_client_error(fd, "missing_filename", NULL);
                return;
            }
            if (!target_user[0]) {
                nm_log_event(LOG_ERROR, "acl missing_user cmd=%s file=%s actor=%s", cmd, filename, ctx->client_username);
                send_client_error(fd, "missing_user", NULL);
                return;
            }

            int set_perm = 0;
            if (is_addacc) {
                char flag[16] = "";
                extract_payload_value(pm.payload, "flag", flag, sizeof(flag));
                if (!flag[0]) {
                    extract_payload_value(pm.payload, "perm", flag, sizeof(flag));
                }
                for (char *p = flag; *p; ++p) *p = (char)toupper((unsigned char)*p);
                if (strcmp(flag, "-R") == 0 || strcmp(flag, "R") == 0 || strcmp(flag, "READ") == 0 || strcmp(flag, "1") == 0) {
                    set_perm = 1;
                } else if (strcmp(flag, "-W") == 0 || strcmp(flag, "W") == 0 || strcmp(flag, "WRITE") == 0 || strcmp(flag, "2") == 0) {
                    set_perm = 2;
                } else {
                    nm_log_event(LOG_ERROR, "acl invalid_flag cmd=%s file=%s actor=%s flag='%s'", cmd, filename, ctx->client_username, flag);
                    send_client_error(fd, "invalid_flag", NULL);
                    return;
                }
            }

            pthread_mutex_lock(&g_file_table_lock);
            if (!g_file_table) {
                pthread_mutex_unlock(&g_file_table_lock);
                nm_log_event(LOG_ERROR, "acl file_not_found cmd=%s file=%s actor=%s user=%s", cmd, filename, ctx->client_username, target_user);
                send_client_error(fd, "file_not_found", NULL);
                return;
            }
            struct FileMetadata *meta = ht_get(g_file_table, filename);
            if (!meta) {
                pthread_mutex_unlock(&g_file_table_lock);
                nm_log_event(LOG_ERROR, "acl file_not_found cmd=%s file=%s actor=%s user=%s", cmd, filename, ctx->client_username, target_user);
                send_client_error(fd, "file_not_found", NULL);
                return;
            }
            const char *creator = meta->creator_username ? meta->creator_username : "";
            const char *actor = ctx->client_username;
            if (!actor || !*actor || strcmp(actor, creator) != 0) {
                pthread_mutex_unlock(&g_file_table_lock);
                nm_log_event(LOG_ERROR, "acl not_creator cmd=%s file=%s actor=%s user=%s", cmd, filename, actor ? actor : "", target_user);
                send_client_error(fd, "not_creator", NULL);
                return;
            }

            int ok = 1;
            int touched_acl = 0;
            if (is_addacc) {
                if (creator[0] && strcmp(target_user, creator) == 0) {
                    /* no-op for creator, keep owner level */
                } else {
                    ok = permissions_set(meta, target_user, set_perm);
                }
                meta->last_edit_time = time(NULL);
                touched_acl = 1;
            } else { /* REMACCESS */
                if (creator[0] && strcmp(target_user, creator) == 0) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    nm_log_event(LOG_ERROR, "acl cannot_remove_creator file=%s actor=%s", filename, actor ? actor : "");
                    send_client_error(fd, "cannot_remove_creator", NULL);
                    return;
                }
                (void)permissions_remove(meta, target_user);
                meta->last_edit_time = time(NULL);
                touched_acl = 1;
            }
            /* Verify stored permission after update */
            int stored = permissions_get(meta, target_user);
            nm_log_event(LOG_CLIENT_REQUEST, "acl_store file=%s user=%s perm=%d", filename, target_user, stored);
            pthread_mutex_unlock(&g_file_table_lock);

            if (!ok) {
                nm_log_event(LOG_ERROR, "acl update_failed cmd=%s file=%s user=%s", cmd, filename, target_user);
                send_client_error(fd, "acl_update_failed", NULL);
                return;
            }

            if (touched_acl) {
                nm_cache_update_acl(filename);
                if (is_remacc) {
                    forward_acl_update_to_storage(filename, target_user, 0, true);
                } else {
                    forward_acl_update_to_storage(filename, target_user, set_perm, false);
                }
            }

            char ack_payload[256];
            snprintf(ack_payload, sizeof(ack_payload),
                     "status=ok;op=%s;filename=%s;user=%s",
                     cmd, filename, target_user);
            nm_log_event(LOG_CLIENT_RESPONSE, "acl ok op=%s file=%s user=%s actor=%s", cmd, filename, target_user, actor ? actor : "");
            send_client_ack(fd, ack_payload);
            return;
        }

        if (is_write || is_undo || is_read || is_stream) {
            if (!filename[0]) {
                fprintf(stderr, "%s request missing filename from %s:%d\n", cmd, peer_ip, peer_port);
                nm_log_event(LOG_ERROR, "missing_filename cmd=%s ip=%s port=%d", cmd, peer_ip, peer_port);
                send_client_error(fd, "missing_filename", NULL);
                return;
            }

            char ss_ip[INET_ADDRSTRLEN] = "";
            int ss_client_port = -1;
            int ss_nm_port = -1;
            fprintf(stderr, "DEBUG: Resolving file '%s' for %s from %s:%d\n", filename, cmd, peer_ip, peer_port);
            if (nm_cache_resolve(filename, ss_ip, sizeof(ss_ip), &ss_client_port, &ss_nm_port) != 0) {
                fprintf(stderr, "%s: file '%s' not found in metadata from %s:%d\n", cmd, filename, peer_ip, peer_port);
                char extra[256];
                snprintf(extra, sizeof(extra), "filename=%s", filename);
                nm_log_event(LOG_ERROR, "file_not_found cmd=%s filename=%s ip=%s port=%d", cmd, filename, peer_ip, peer_port);
                send_client_error(fd, "file_not_found", extra);
                return;
            }

            /* Enforce ACL for READ/WRITE: creator or sufficient permission */
            if (is_write || is_read) {
                int required = is_write ? 2 : 1;
                const char *actor = ctx->client_username;
                if (!has_required_permission(filename, actor, required)) {
                    char extra[256];
                    snprintf(extra, sizeof(extra), "op=%s;filename=%s;user=%s",
                             cmd, filename, (actor && *actor) ? actor : "");
                    nm_log_event(LOG_ERROR, "permission_denied %s", extra);
                    send_client_error(fd, "permission_denied", extra);
                    return;
                }
            }

            fprintf(stderr, "DEBUG: File '%s' resolved to ss_ip=%s, ss_port=%d\n", filename, ss_ip, ss_client_port);

            ProtocolMessage response;
            memset(&response, 0, sizeof(response));
            response.type = MSG_ACK;
            response.sender = ROLE_NAME_SERVER;
            response.target = ROLE_CLIENT;
            response.payload_length = snprintf(response.payload, sizeof(response.payload),
                                               "cmd=%s;ss_ip=%s;client_port=%d", cmd, ss_ip, ss_client_port);
            if (response.payload_length < 0) {
                response.payload_length = 0;
                response.payload[0] = '\0';
            }

            fprintf(stderr, "DEBUG: Sending %s response with payload: %s\n", cmd, response.payload);
            printf("Sending %s storage server info to client: ip=%s, port=%d\n", cmd, ss_ip, ss_client_port);
            fflush(stdout);

            int send_rc = send_message(fd, &response);
            fprintf(stderr, "DEBUG: send_message returned %d\n", send_rc);
        
            return;
        }

        struct storage_server_entry target;
        ssize_t target_index = -1;
        if (!storage_select_round_robin(&target, &target_index)) {
            fprintf(stderr, "No storage servers available to handle client request\n");
            send_client_error(fd, "no_storage_servers", NULL);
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

        if (is_create && filename[0] && file_metadata_exists(filename)) {
            fprintf(stderr, "Rejecting CREATE for existing file '%s' from %s:%d\n", filename, peer_ip, peer_port);
            char extra[256];
            snprintf(extra, sizeof(extra), "filename=%s", filename);
            send_client_error(fd, "file_exists", extra);
            return;
        }

        /* For CREATE, retry across storage servers until one ACKs */
        if (is_create) {
            bool success = false;
            bool tried[MAX_STORAGE_SERVERS] = {0};
            int attempts = 0;
            for (int i = 0; i < MAX_STORAGE_SERVERS; ++i) {
                struct storage_server_entry t;
                ssize_t idx = -1;
                if (!storage_select_round_robin(&t, &idx)) {
                    if (attempts == 0) {
                        fprintf(stderr, "No storage servers available to handle CREATE\n");
                        send_client_error(fd, "no_storage_servers", NULL);
                    }
                    break;
                }
                if (idx >= 0 && idx < MAX_STORAGE_SERVERS && tried[idx]) {
                    continue;
                }
                if (idx >= 0 && idx < MAX_STORAGE_SERVERS) {
                    tried[idx] = true;
                }
                attempts++;

                fprintf(stderr, "CREATE attempt %d: forwarding to storage %s:%d\n", attempts, t.ip, t.nm_port);
                ProtocolMessage stor_resp;
                memset(&stor_resp, 0, sizeof(stor_resp));
                int frc = storage_forward_request(&t, &forward_pm, &stor_resp);
                if (frc == 0 && stor_resp.type == MSG_ACK) {
                    const char *storage_payload = stor_resp.payload && stor_resp.payload[0]
                                                  ? stor_resp.payload
                                                  : "status=ok";
                    send_client_ack(fd, storage_payload);

                    /* Record metadata after successful creation */
                    if (filename[0]) {
                        const char *owner_for_record = owner[0] ? owner : ctx->client_username;
                        int rec_rc = record_file_metadata(filename,
                                                          t.ip[0] ? t.ip : peer_ip,
                                                          t.nm_port,
                                                          t.client_port,
                                                          owner_for_record);
                        if (rec_rc == 1) {
                            fprintf(stderr, "Race: file '%s' already recorded; acknowledging client anyway\n", filename);
                        } else if (rec_rc != 0) {
                            fprintf(stderr, "Failed to record metadata for '%s' (rc=%d)\n", filename, rec_rc);
                        }
                    }
                    success = true;
                    break;
                }

                /* Log reason and continue to next server */
                if (frc == -2) {
                    fprintf(stderr, "CREATE attempt %d: storage unreachable %s:%d\n", attempts, t.ip, t.nm_port);
                } else if (frc == 1 && stor_resp.type == MSG_ERROR) {
                    fprintf(stderr, "CREATE attempt %d: storage %s:%d returned error '%s'\n",
                            attempts, t.ip, t.nm_port, stor_resp.payload);
                } else {
                    fprintf(stderr, "CREATE attempt %d: forwarding failed to %s:%d (rc=%d)\n",
                            attempts, t.ip, t.nm_port, frc);
                }
            }

            if (!success) {
                char extra3[64];
                snprintf(extra3, sizeof(extra3), "attempts=%d", attempts);
                send_client_error(fd, "create_failed", extra3);
            }
            return;
        }

        ProtocolMessage storage_resp;
        memset(&storage_resp, 0, sizeof(storage_resp));
        int forward_rc = storage_forward_request(&target, &forward_pm, &storage_resp);
        if (forward_rc == 0 && storage_resp.type == MSG_ACK) {
            const char *storage_payload = storage_resp.payload && storage_resp.payload[0]
                                          ? storage_resp.payload
                                          : "status=ok";
            send_client_ack(fd, storage_payload);

            if (is_create && filename[0]) {
                const char *owner_for_record = owner[0] ? owner : ctx->client_username;
                int rec_rc = record_file_metadata(filename,
                                                  target.ip[0] ? target.ip : peer_ip,
                                                  target.nm_port,
                                                  target.client_port,
                                                  owner_for_record);
                if (rec_rc == 1) {
                    fprintf(stderr, "Race: file '%s' already recorded; informing client\n", filename);
                    char extra[256];
                    snprintf(extra, sizeof(extra), "filename=%s", filename);
                    send_client_error(fd, "file_exists", extra);
                } else if (rec_rc != 0) {
                    fprintf(stderr, "Failed to record metadata for '%s' (rc=%d)\n", filename, rec_rc);
                }
            } else if (is_delete && filename[0]) {
                if (!remove_file_metadata_entry(filename)) {
                    fprintf(stderr, "DELETE ack but metadata missing for '%s'\n", filename);
                }
            }
        } else if (forward_rc == 1 && storage_resp.type == MSG_ERROR) {
            const char *storage_payload = storage_resp.payload ? storage_resp.payload : "";
            bool not_found = strstr(storage_payload, "file_not_found") != NULL ||
                             strstr(storage_payload, "FILE_NOT_FOUND") != NULL;

            if (is_delete && not_found) {
                remove_file_metadata_entry(filename);
                send_client_error(fd, "file_not_found", NULL);
            } else {
                send_client_error(fd, "storage_error", storage_payload[0] ? (char *)storage_payload : NULL);
            }
        } else {
            fprintf(stderr, "Failed to forward %s to storage server %s:%d\n", cmd, target.ip, target.nm_port);
            if (forward_rc == -2) {
                char extra[256];
                snprintf(extra, sizeof(extra), "ip=%s;port=%d",
                         target.ip[0] ? target.ip : peer_ip,
                         target.nm_port);
                send_client_error(fd, "storage_unreachable", extra);
            }
            if (is_create && filename[0]) {
                remove_file_metadata_entry(filename);
            }
        }
        return;
    }

    fprintf(stderr, "Unhandled client message type from %s:%d\n", peer_ip, peer_port);
}

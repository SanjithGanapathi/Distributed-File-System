#include "../include/nm_client.h"
#include "../include/nm_utils.h"
#include "../include/nm_storage.h"
#include "../include/hashtable.h"
#include "../include/nm_helpers.h"
#include "../include/nm_info.h"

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
    return removed;
}

static int resolve_file_storage_server(const char *filename,
                                       char *out_ip,
                                       size_t out_ip_len,
                                       int *out_port) {
    if (!filename || !*filename || !out_ip || !out_port) {
        return -1;
    }

    int rc = -1;
    pthread_mutex_lock(&g_file_table_lock);
    if (g_file_table) {
        struct FileMetadata *meta = ht_get(g_file_table, filename);
        if (meta && meta->storage_server_ip && meta->storage_server_ip[0]) {
            strncpy(out_ip, meta->storage_server_ip, out_ip_len - 1);
            out_ip[out_ip_len - 1] = '\0';
            *out_port = meta->ss_client_port;
            rc = 0;
        }
    }
    pthread_mutex_unlock(&g_file_table_lock);
    return rc;
}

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

    if (pm.type == MSG_REGISTER && pm.sender == ROLE_CLIENT && pm.target == ROLE_NAME_SERVER) {
        if (ctx->registered) {
            fprintf(stderr, "Duplicate client REGISTER from %s:%d ignored\n", peer_ip, peer_port);
            return;
        }
        char username[MAX_USERNAME_LEN];
        if (parse_username_from_body(pm.payload, username, sizeof(username)) == 0) {
            printf("New client: username=%s, ip=%s, port=%d\n", username, peer_ip, peer_port);
            fflush(stdout);
            char ack_payload[MAX_PAYLOAD_SIZE];
            snprintf(ack_payload, sizeof(ack_payload), "status=ok;username=%s", username);
            send_client_ack(fd, ack_payload);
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

            /* Try ACL-style commands: ADDACCESS / REMACCESS */
            char op[16] = ""; int acl_perm = 0;
            char acl_file[MAX_FILENAME_LEN] = "";
            char acl_user[MAX_USERNAME_LEN] = "";
            if (parse_acl_command(pm.payload, op, sizeof(op), &acl_perm,
                                  acl_file, sizeof(acl_file),
                                  acl_user, sizeof(acl_user)) == 0) {
                /* Validate file exists */
                pthread_mutex_lock(&g_file_table_lock);
                if (!g_file_table) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    send_client_error(fd, "file_not_found", NULL);
                    return;
                }
                struct FileMetadata *meta = ht_get(g_file_table, acl_file);
                if (!meta) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    send_client_error(fd, "file_not_found", NULL);
                    return;
                }
                const char *creator = meta->creator_username ? meta->creator_username : "";
                const char *actor = ctx->client_username;
                if (!actor || !*actor || strcmp(actor, creator) != 0) {
                    pthread_mutex_unlock(&g_file_table_lock);
                    send_client_error(fd, "not_creator", NULL);
                    return;
                }

                int ok = 1;
                if (strcmp(op, "ADDACCESS") == 0) {
                    /* Do not reduce owner's permission; if target is creator, keep owner */
                    if (creator[0] && strcmp(acl_user, creator) == 0) {
                        /* no-op, still ack */
                    } else {
                        ok = permissions_set(meta, acl_user, acl_perm);
                    }
                    meta->last_edit_time = time(NULL);
                } else if (strcmp(op, "REMACCESS") == 0) {
                    if (creator[0] && strcmp(acl_user, creator) == 0) {
                        pthread_mutex_unlock(&g_file_table_lock);
                        send_client_error(fd, "cannot_remove_creator", NULL);
                        return;
                    }
                    (void)permissions_remove(meta, acl_user); /* ok even if not present */
                    meta->last_edit_time = time(NULL);
                }
                pthread_mutex_unlock(&g_file_table_lock);

                if (!ok) {
                    send_client_error(fd, "acl_update_failed", NULL);
                    return;
                }

                char ack_payload[256];
                snprintf(ack_payload, sizeof(ack_payload),
                         "status=ok;op=%s;filename=%s;user=%s",
                         op, acl_file, acl_user);
                send_client_ack(fd, ack_payload);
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

        if (!is_create && !is_delete && !is_write && !is_undo && !is_read && !is_stream && !is_info) {
            fprintf(stderr, "Unsupported client command '%s' from %s:%d\n", cmd, peer_ip, peer_port);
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

        if (is_info) {
            if (!filename[0]) {
                send_client_error(fd, "missing_filename", NULL);
                return;
            }
            (void)nm_handle_info(ctx, fd, peer_ip, peer_port, filename);
            return;
        }

        if (is_write || is_undo || is_read || is_stream) {
            if (!filename[0]) {
                fprintf(stderr, "%s request missing filename from %s:%d\n", cmd, peer_ip, peer_port);
                send_client_error(fd, "missing_filename", NULL);
                return;
            }

            char ss_ip[INET_ADDRSTRLEN] = "";
            int ss_port = -1;
            fprintf(stderr, "DEBUG: Resolving file '%s' for %s from %s:%d\n", filename, cmd, peer_ip, peer_port);
            if (resolve_file_storage_server(filename, ss_ip, sizeof(ss_ip), &ss_port) != 0) {
                fprintf(stderr, "%s: file '%s' not found in metadata from %s:%d\n", cmd, filename, peer_ip, peer_port);
                char extra[256];
                snprintf(extra, sizeof(extra), "filename=%s", filename);
                send_client_error(fd, "file_not_found", extra);
                return;
            }

            fprintf(stderr, "DEBUG: File '%s' resolved to ss_ip=%s, ss_port=%d\n", filename, ss_ip, ss_port);

            ProtocolMessage response;
            memset(&response, 0, sizeof(response));
            response.type = MSG_ACK;
            response.sender = ROLE_NAME_SERVER;
            response.target = ROLE_CLIENT;
            response.payload_length = snprintf(response.payload, sizeof(response.payload),
                                               "cmd=%s;ss_ip=%s;client_port=%d", cmd, ss_ip, ss_port);
            if (response.payload_length < 0) {
                response.payload_length = 0;
                response.payload[0] = '\0';
            }

            fprintf(stderr, "DEBUG: Sending %s response with payload: %s\n", cmd, response.payload);
            printf("Sending %s storage server info to client: ip=%s, port=%d\n", cmd, ss_ip, ss_port);
            fflush(stdout);

            int send_rc = send_message(fd, &response);
            fprintf(stderr, "DEBUG: send_message returned %d\n", send_rc);
            printf("Ganduu \n");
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
                            fprintf(stderr, "Race: file '%s' already recorded; informing client\n", filename);
                            char extra2[256];
                            snprintf(extra2, sizeof(extra2), "filename=%s", filename);
                            send_client_error(fd, "file_exists", extra2);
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

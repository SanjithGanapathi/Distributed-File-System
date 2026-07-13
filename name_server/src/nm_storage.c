#include "../include/nm_storage.h"
#include "../include/nm_utils.h"
#include "../include/hashtable.h"
#include "../include/nm_helpers.h"
#include "../include/nm_log.h"

static pthread_mutex_t storage_lock = PTHREAD_MUTEX_INITIALIZER;
static struct storage_server_entry storage_servers[MAX_STORAGE_SERVERS];
static size_t storage_server_count = 0;
static size_t storage_rr_index = 0;

#define MAX_SS_FILES 256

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

    nm_log_event(LOG_SS_REGISTER, "ip=%s nm_port=%d client_port=%d files_listed=%zu",
                 ss_ip[0] ? ss_ip : (peer_ip ? peer_ip : ""),
                 ss_nm_port,
                 ss_client_port > 0 ? ss_client_port : peer_port,
                 listed_files);

    /* Reconcile reported files with the global file metadata table. */
    const char *resolved_server_ip = ss_ip[0] ? ss_ip : (peer_ip ? peer_ip : "");
    int resolved_client_port = ss_client_port > 0 ? ss_client_port : peer_port;
    if (listed_files > 0 && resolved_server_ip[0]) {
        pthread_mutex_lock(&g_file_table_lock);
        if (!g_file_table) {
            g_file_table = ht_create(0);
        }
        if (g_file_table) {
            for (size_t i = 0; i < listed_files; ++i) {
                const char *fname = file_names[i];
                if (!fname || !fname[0]) continue;

                struct FileMetadata *pre = ht_get(g_file_table, fname);
                struct FileMetadata *meta = ht_insert(g_file_table, fname);
                if (!meta) {
                    fprintf(stderr, "Failed to upsert metadata for file '%s' during SS register\n", fname);
                    continue;
                }

                if (meta->storage_server_ip) {
                    free(meta->storage_server_ip);
                }
                meta->storage_server_ip = strdup(resolved_server_ip);
                if (!meta->storage_server_ip) {
                    fprintf(stderr, "Out of memory setting storage_server_ip for '%s'\n", fname);
                }
                meta->ss_ns_port = ss_nm_port;
                meta->ss_client_port = resolved_client_port;

                if (pre == NULL) {
                    /* New entry: fill other details, keep ACL empty */
                    meta->time_of_creation = time(NULL);
                    meta->last_edit_time = meta->time_of_creation;
                    if (meta->creator_username) {
                        free(meta->creator_username);
                        meta->creator_username = NULL;
                    }
                    meta->permissions_head = NULL; /* empty ACL */
                }
            }
        }
        pthread_mutex_unlock(&g_file_table_lock);
    }

    return 0;
}

bool storage_select_round_robin(struct storage_server_entry *out, ssize_t *index_out) {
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

/* feat: select a replica SS different from the primary index */
bool storage_select_replica(ssize_t primary_index,
                             struct storage_server_entry *out,
                             ssize_t *index_out) {
    if (!out) return false;

    bool found = false;
    pthread_mutex_lock(&storage_lock);
    for (size_t i = 0; i < storage_server_count; ++i) {
        if ((ssize_t)i == primary_index) continue;
        if (storage_servers[i].active) {
            *out = storage_servers[i];
            if (index_out) *index_out = (ssize_t)i;
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&storage_lock);
    return found;
}

/* feat: mark a storage server as inactive at the given registry index */
void storage_mark_inactive(ssize_t index) {
    if (index < 0 || index >= MAX_STORAGE_SERVERS) return;
    pthread_mutex_lock(&storage_lock);
    if ((size_t)index < storage_server_count) {
        storage_servers[index].active = false;
        fprintf(stderr, "[heartbeat] marked SS[%zd] %s:%d as INACTIVE\n",
                index,
                storage_servers[index].ip,
                storage_servers[index].nm_port);
        nm_log_event(LOG_ERROR, "heartbeat: SS[%zd] %s:%d unreachable -> inactive",
                     index,
                     storage_servers[index].ip,
                     storage_servers[index].nm_port);
    }
    pthread_mutex_unlock(&storage_lock);
}

/* feat: return true if the SS at ip:nm_port is currently active */
bool storage_is_active(const char *ip, int nm_port) {
    if (!ip) return false;
    bool active = false;
    pthread_mutex_lock(&storage_lock);
    for (size_t i = 0; i < storage_server_count; ++i) {
        if (strcmp(storage_servers[i].ip, ip) == 0 &&
            storage_servers[i].nm_port == nm_port) {
            active = storage_servers[i].active;
            break;
        }
    }
    pthread_mutex_unlock(&storage_lock);
    return active;
}

/* feat: ping every active SS; mark unreachable ones inactive.
 * Called by the heartbeat background thread every 5 seconds. */
void storage_ping_all(void) {
    /* Take a snapshot of the registry so we don't hold the lock during I/O */
    struct storage_server_entry snap[MAX_STORAGE_SERVERS];
    ssize_t indices[MAX_STORAGE_SERVERS];
    size_t n = 0;

    pthread_mutex_lock(&storage_lock);
    for (size_t i = 0; i < storage_server_count; ++i) {
        if (storage_servers[i].active) {
            snap[n] = storage_servers[i];
            indices[n] = (ssize_t)i;
            ++n;
        }
    }
    pthread_mutex_unlock(&storage_lock);

    for (size_t i = 0; i < n; ++i) {
        ProtocolMessage ping, pong;
        memset(&ping, 0, sizeof(ping));
        memset(&pong, 0, sizeof(pong));
        ping.type     = MSG_REQUEST;
        ping.sender   = ROLE_NAME_SERVER;
        ping.target   = ROLE_STORAGE_SERVER;
        ping.payload_length = snprintf(ping.payload, sizeof(ping.payload),
                                       "cmd=PING");
        if (ping.payload_length < 0) ping.payload_length = 0;

        int rc = storage_forward_request(&snap[i], &ping, &pong);
        if (rc != 0 || pong.type != MSG_ACK) {
            storage_mark_inactive(indices[i]);
        } else {
            /* Re-activate if it was previously marked inactive and is back */
            pthread_mutex_lock(&storage_lock);
            if ((size_t)indices[i] < storage_server_count &&
                !storage_servers[indices[i]].active) {
                storage_servers[indices[i]].active = true;
                fprintf(stderr, "[heartbeat] SS[%zd] %s:%d is back ACTIVE\n",
                        indices[i], snap[i].ip, snap[i].nm_port);
                nm_log_event(LOG_SS_REGISTER,
                             "heartbeat: SS[%zd] %s:%d recovered -> active",
                             indices[i], snap[i].ip, snap[i].nm_port);
            }
            pthread_mutex_unlock(&storage_lock);
        }
    }
}


int storage_forward_request(const struct storage_server_entry *target,
                            const ProtocolMessage *request,
                            ProtocolMessage *response_out) {
    if (!target || !request) return -1;

    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        nm_log_errno("socket", "storage forward to %s:%d", target->ip, target->nm_port);
        perror("socket (storage forward)");
        return -1;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)target->nm_port);
    if (inet_pton(AF_INET, target->ip, &addr.sin_addr) != 1) {
        fprintf(stderr, "Invalid storage server IP '%s'\n", target->ip);
        nm_log_event(LOG_ERROR, "invalid storage ip '%s'", target->ip);
        close(sock);
        return -1;
    }

    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        nm_log_errno("connect", "to %s:%d", target->ip, target->nm_port);
        perror("connect storage");
        close(sock);
        return -2;
    }

    char outbuf[MAX_MSG_SIZE];
    serialize_message(request, outbuf);
    /* Log outbound SS request */
    nm_log_packet(LOG_SS_REQUEST, "out", request);
    size_t to_send = strlen(outbuf);
    ssize_t sent = send(sock, outbuf, to_send, 0);
    if (sent < 0 || (size_t)sent != to_send) {
        nm_log_errno("send", "storage request to %s:%d", target->ip, target->nm_port);
        perror("send storage request");
        close(sock);
        return -1;
    }

    if (!response_out) {
        close(sock);
        return 0;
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
                ProtocolMessage resp;
                int drc = deserialize_message(inbuf, &resp);
                if (drc == 0) {
                    *response_out = resp;
                    nm_log_packet(LOG_SS_RESPONSE, "in", &resp);
                    if (resp.type == MSG_ACK) {
                        printf("ACK from storage %s:%d -> payload='%s'\n",
                               target->ip, target->nm_port,
                               resp.payload);
                        fflush(stdout);
                        rc = 0;
                    } else if (resp.type == MSG_ERROR) {
                        fprintf(stderr, "Storage %s:%d returned error '%s'\n",
                                target->ip, target->nm_port, resp.payload);
                        nm_log_event(LOG_ERROR, "storage error from %s:%d '%s'",
                                     target->ip, target->nm_port, resp.payload ? resp.payload : "");
                        rc = 1;
                    } else {
                        fprintf(stderr, "Unexpected response type %d from storage %s:%d -> '%s'\n",
                                resp.type, target->ip, target->nm_port, inbuf);
                        nm_log_event(LOG_ERROR, "unexpected response type=%d from %s:%d", resp.type, target->ip, target->nm_port);
                    }
                } else {
                    fprintf(stderr, "Failed to parse response from storage %s:%d -> '%s'\n",
                            target->ip, target->nm_port, inbuf);
                    nm_log_event(LOG_ERROR, "failed to parse storage response from %s:%d", target->ip, target->nm_port);
                }
                break;
            }
        } else if (r == 0) {
            break;
        } else {
            if (errno == EINTR) continue;
            nm_log_errno("recv", "from %s:%d", target->ip, target->nm_port);
            perror("recv storage ack");
            break;
        }
    }

    close(sock);
    return rc;
}

void nm_handle_storage_message(struct connection_ctx *ctx,
                               char *line,
                               const char *peer_ip,
                               int peer_port) {
    if (!ctx || !line) return;

    ProtocolMessage pm;
    int rc = deserialize_message(line, &pm);
    fprintf(stderr, "DEBUG[storage]: raw line(%zu)='%s'\n", strlen(line), line);
    fprintf(stderr, "DEBUG[storage]: deserialize rc=%d, payload_length=%d, payload='%s'\n",
            rc, pm.payload_length, pm.payload);
    if (rc != 0) {
        fprintf(stderr, "Malformed storage message from %s:%d\n", peer_ip, peer_port);
        return;
    }
    nm_log_packet(LOG_SS_REQUEST, "in", &pm);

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
                send_storage_error(ctx->fd, "registry_full");
                return;
            }

            ctx->registered = true;
            ctx_set_storage_info(ctx, resolved_ip, resolved_nm_port, resolved_client_port, index);
            send_storage_ack(ctx->fd, "status=ok");
        }
        return;
    }

    if (!ctx->registered) {
        fprintf(stderr, "Storage server %s:%d sent message before REGISTER\n", peer_ip, peer_port);
        return;
    }

    fprintf(stderr, "Unhandled storage message type from %s:%d\n", peer_ip, peer_port);
}

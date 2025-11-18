#include "../include/nm_helpers.h"
#include "../include/nm_log.h"

void ctx_set_storage_info(struct connection_ctx *ctx,
                          const char *ip,
                          int nm_port,
                          int client_port,
                          ssize_t registry_index) {
    if (!ctx || !ip) return;

    memset(&ctx->storage_info, 0, sizeof(ctx->storage_info));
    strncpy(ctx->storage_info.ip, ip, sizeof(ctx->storage_info.ip) - 1);
    ctx->storage_info.ip[sizeof(ctx->storage_info.ip) - 1] = '\0';
    ctx->storage_info.nm_port = nm_port;
    ctx->storage_info.client_port = client_port;
    ctx->storage_info.active = true;
    ctx->storage_registry_index = registry_index;
}

int send_message(int fd, const ProtocolMessage *msg) {
    if (fd < 0 || !msg) return -1;

    char outbuf[MAX_MSG_SIZE];
    serialize_message(msg, outbuf);
    /* Log every outbound packet */
    nm_log_event_t et = LOG_CLIENT_RESPONSE;
    if (msg->target == ROLE_STORAGE_SERVER) et = LOG_SS_REQUEST;
    else if (msg->target == ROLE_CLIENT) et = LOG_CLIENT_RESPONSE;
    else et = LOG_CLIENT_REQUEST;
    nm_log_packet(et, "out", msg);
    size_t to_send = strlen(outbuf);
    
    size_t total_sent = 0;
    while (total_sent < to_send) {
        ssize_t sent = send(fd, outbuf + total_sent, to_send - total_sent, 0);
        if (sent < 0) {
            if (errno == EINTR) continue;
            nm_log_errno("send", "failed to send %s packet", message_type_str(msg->type));
            perror("send");
            return -1;
        }
        if (sent == 0) {
            fprintf(stderr, "send_message: connection closed by peer\n");
            nm_log_event(LOG_ERROR, "connection closed by peer while sending");
            return -1;
        }
        total_sent += (size_t)sent;
    }
    return 0;
}

int send_client_ack(int fd, const char *payload) {
    if (fd < 0) return -1;

    ProtocolMessage ack;
    memset(&ack, 0, sizeof(ack));
    ack.type = MSG_ACK;
    ack.sender = ROLE_NAME_SERVER;
    ack.target = ROLE_CLIENT;

    if (payload && *payload) {
        ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "%s", payload);
    } else {
        ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok");
    }

    if (ack.payload_length < 0) {
        ack.payload_length = 0;
        ack.payload[0] = '\0';
    }

    return send_message(fd, &ack);
}

int send_client_error(int fd, const char *reason, const char *extra_info) {
    if (fd < 0 || !reason) return -1;

    ProtocolMessage error;
    memset(&error, 0, sizeof(error));
    error.type = MSG_ERROR;
    error.sender = ROLE_NAME_SERVER;
    error.target = ROLE_CLIENT;

    if (extra_info && *extra_info) {
        error.payload_length = snprintf(error.payload, sizeof(error.payload),
                                        "status=fail;reason=%s;%s", reason, extra_info);
    } else {
        error.payload_length = snprintf(error.payload, sizeof(error.payload),
                                        "status=fail;reason=%s", reason);
    }

    if (error.payload_length < 0) {
        error.payload_length = 0;
        error.payload[0] = '\0';
    }

    return send_message(fd, &error);
}

int send_storage_ack(int fd, const char *payload) {
    if (fd < 0) return -1;

    ProtocolMessage ack;
    memset(&ack, 0, sizeof(ack));
    ack.type = MSG_ACK;
    ack.sender = ROLE_NAME_SERVER;
    ack.target = ROLE_STORAGE_SERVER;

    if (payload && *payload) {
        ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "%s", payload);
    } else {
        ack.payload_length = snprintf(ack.payload, sizeof(ack.payload), "status=ok");
    }

    if (ack.payload_length < 0) {
        ack.payload_length = 0;
        ack.payload[0] = '\0';
    }

    return send_message(fd, &ack);
}

int send_storage_error(int fd, const char *reason) {
    if (fd < 0 || !reason) return -1;

    ProtocolMessage error;
    memset(&error, 0, sizeof(error));
    error.type = MSG_ERROR;
    error.sender = ROLE_NAME_SERVER;
    error.target = ROLE_STORAGE_SERVER;

    error.payload_length = snprintf(error.payload, sizeof(error.payload),
                                    "status=fail;reason=%s", reason);

    if (error.payload_length < 0) {
        error.payload_length = 0;
        error.payload[0] = '\0';
    }

    return send_message(fd, &error);
}

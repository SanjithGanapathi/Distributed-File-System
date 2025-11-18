#define _POSIX_C_SOURCE 200112L
#include "client_nm.h"
#include <string.h>

int nm_send_kv_request(sock_t sock, const char *cmd, const char *kv, ProtocolMessage *out_resp) {
    if (!cmd) return -1;

    char payload[MAX_PAYLOAD_SIZE];
    if (kv && kv[0]) {
        snprintf(payload, sizeof(payload), "cmd=%s;%s", cmd, kv);
    } else {
        snprintf(payload, sizeof(payload), "cmd=%s", cmd);
    }

    ProtocolMessage req; memset(&req, 0, sizeof(req));
    req.type = MSG_REQUEST;
    req.sender = ROLE_CLIENT;
    req.target = ROLE_NAME_SERVER;
    strncpy(req.payload, payload, sizeof(req.payload)-1);
    req.payload_length = (int)strlen(req.payload);

    char out[MAX_MSG_SIZE];
    serialize_message(&req, out);
    if (send_line(sock, out) != 0) return -1;

    char line[MAX_MSG_SIZE];
    int r = recv_line(sock, line, sizeof(line));
    if (r <= 0) return -1;

    ProtocolMessage resp; memset(&resp, 0, sizeof(resp));
    if (deserialize_message(line, &resp) != 0) return -1;

    if (out_resp) *out_resp = resp;

    // Treat ACK and RESPONSE as success. Some NM flows (e.g., non-streaming replies)
    // may choose RESPONSE; errors are sent as MSG_ERROR.
    if (resp.type == MSG_ACK || resp.type == MSG_RESPONSE) return 0;
    if (resp.type == MSG_ERROR) return 1;
    return 2; // unexpected message type
}

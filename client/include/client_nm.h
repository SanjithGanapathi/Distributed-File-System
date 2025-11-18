#ifndef CLIENT_NM_H
#define CLIENT_NM_H

#include "client_net.h"
#include "protocol_common.h"

// Sends a REQUEST with payload formatted as: "cmd=<cmd>;<kv>"
// Waits for a single-line response and parses it into out_resp (if not NULL).
// Returns 0 on ACK, >0 on ERROR (and leaves resp in out_resp), <0 on transport/parse error.
int nm_send_kv_request(sock_t sock, const char *cmd, const char *kv, ProtocolMessage *out_resp);

#endif // CLIENT_NM_H

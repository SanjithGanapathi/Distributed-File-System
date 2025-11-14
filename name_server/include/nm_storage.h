#ifndef NM_STORAGE_H
#define NM_STORAGE_H

#include "nm_internal.h"
#include "../../common/include/protocol_common.h"

bool storage_select_round_robin(struct storage_server_entry *out, ssize_t *index_out);
/* storage_forward_request returns:
 *   0 on success (storage ACK received)
 *   1 when storage returned MSG_ERROR (response_out populated)
 *  -1 on transport/parse failure (response_out undefined)
 *  -2 when TCP connect() to storage fails (response_out undefined)
 */
int storage_forward_request(const struct storage_server_entry *target,
                            const ProtocolMessage *request,
                            ProtocolMessage *response_out);
void nm_handle_storage_message(struct connection_ctx *ctx,
                               char *line,
                               const char *peer_ip,
                               int peer_port);

#endif /* NM_STORAGE_H */

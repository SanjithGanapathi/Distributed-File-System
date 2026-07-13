#ifndef NM_STORAGE_H
#define NM_STORAGE_H

#include "nm_internal.h"
#include "../../common/include/protocol_common.h"

bool storage_select_round_robin(struct storage_server_entry *out, ssize_t *index_out);

/* Pick a replica SS that is different from primary_index.
 * Returns false if no other active SS is available. */
bool storage_select_replica(ssize_t primary_index,
                             struct storage_server_entry *out,
                             ssize_t *index_out);

/* Mark the SS at registry_index as inactive (used by heartbeat on failure). */
void storage_mark_inactive(ssize_t index);

/* Ping every active SS and mark unreachable ones inactive.
 * Called by the heartbeat thread. */
void storage_ping_all(void);

/* Return true if the SS identified by ip:nm_port is currently marked active. */
bool storage_is_active(const char *ip, int nm_port);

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

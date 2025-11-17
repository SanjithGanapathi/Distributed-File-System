#ifndef NM_INFO_H
#define NM_INFO_H

#include "nm_internal.h"
#include "hashtable.h"
#include "nm_helpers.h"
#include "nm_storage.h"
#include "../../common/include/protocol_common.h"

/*
 * INFO command support (client -> name server)
 *
 * Plain-text form expected from clients:
 *   INFO <filename>
 *
 * Key-value form also supported (for consistency with other commands):
 *   cmd=INFO;filename=<filename>
 *
 * Name server behavior:
 * - Looks up <filename> in the global hashtable under g_file_table_lock
 * - Finds the associated storage server (meta->storage_server_ip, meta->ss_ns_port)
 * - Forwards a request to storage server asking for file details
 *   Expected storage response payload keys:
 *     time_of_creation, last_edit_time, filesize
 *   Storage response type may be MSG_ACK or MSG_RESPONSE; errors as MSG_ERROR
 * - Name server then sends a MSG_RESPONSE to the client containing:
 *     cmd=INFO;filename=<f>;time_of_creation=...;last_edit_time=...;filesize=...;
 *     creator=<creator_username>;perms=<user1:RW,user2:R,...>
 * - On error, sends MSG_ERROR with appropriate reason (file_not_found, storage_unreachable, storage_error, missing_filename)
 */

int nm_handle_info(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port,
                   const char *filename);

/* Try to parse and handle an INFO command from a plain-text payload.
 * Returns 1 if handled (response sent), 0 if not an INFO command, -1 on parse error.
 */
int nm_try_handle_info_plain(struct connection_ctx *ctx,
                             int client_fd,
                             const char *peer_ip,
                             int peer_port,
                             const char *payload);

#endif /* NM_INFO_H */

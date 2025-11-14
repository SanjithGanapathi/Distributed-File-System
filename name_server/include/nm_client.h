#ifndef NM_CLIENT_H
#define NM_CLIENT_H

#include "nm_internal.h"
#include "../../common/include/protocol_common.h"

void nm_handle_client_message(struct connection_ctx *ctx,
                              const char *peer_ip,
                              int peer_port,
                              char *line);

#endif /* NM_CLIENT_H */

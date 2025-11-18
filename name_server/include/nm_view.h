#ifndef NM_VIEW_H
#define NM_VIEW_H

#include "nm_internal.h"
#include "nm_utils.h"
#include "nm_storage.h"
#include "nm_log.h"
#include "../../common/include/protocol_common.h"

int nm_handle_view(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port,
                   bool list_all,
                   bool long_list);

int nm_try_handle_view_plain(struct connection_ctx *ctx,
                             int client_fd,
                             const char *peer_ip,
                             int peer_port,
                             const char *payload);

#endif /* NM_VIEW_H */

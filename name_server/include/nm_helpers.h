#ifndef NM_HELPERS_H
#define NM_HELPERS_H

#include "nm_internal.h"
#include "../../common/include/protocol_common.h"

/* Context initialization helpers */

void ctx_set_storage_info(struct connection_ctx *ctx,
                          const char *ip,
                          int nm_port,
                          int client_port,
                          ssize_t registry_index);

/* Message sending helpers */

int send_client_ack(int fd, const char *payload);

int send_client_error(int fd, const char *reason, const char *extra_info);

int send_storage_ack(int fd, const char *payload);

int send_storage_error(int fd, const char *reason);

int send_message(int fd, const ProtocolMessage *msg);

#endif /* NM_HELPERS_H */

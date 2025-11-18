#ifndef NM_USERS_H
#define NM_USERS_H

#include "libraries.h"
#include "nm_internal.h"
#include "nm_helpers.h"
#include "nm_log.h"
#include "../../common/include/protocol_common.h"

/* Thread-safe user registry API */
void users_init(void);
void users_shutdown(void);
/* Adds username to registry if not already present. Returns 1 on add/new, 0 if already present, -1 on error */
int users_add(const char *username);
/* Serializes user list into buffer as comma-separated usernames. Returns count of users included */
int users_serialize(char *out, size_t out_len);

/* Handle LIST as a key-value cmd=LIST;... path */
int nm_handle_list(struct connection_ctx *ctx,
                   int client_fd,
                   const char *peer_ip,
                   int peer_port);

/* Try to parse and handle a plain-text LIST command ("LIST").
 * Returns 1 if handled (response sent), 0 if not an LIST command, -1 on error.
 */
int nm_try_handle_list_plain(struct connection_ctx *ctx,
                             int client_fd,
                             const char *peer_ip,
                             int peer_port,
                             const char *payload);

#endif /* NM_USERS_H */

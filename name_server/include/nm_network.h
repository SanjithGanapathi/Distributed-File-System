#ifndef NM_NETWORK_H
#define NM_NETWORK_H

/* Minimal, portable includes required by the network public API.
 * Avoid depending on the project's broader (and partially incomplete)
 * headers to keep this module self-contained and easily compilable.
 */

#include "../include/libraries.h"



/* Public API for the name-server network subsystem. */

/* Initialize network subsystem and start listening on bind_ip:client_port for clients
 * and storage_port for storage servers. If bind_ip is NULL or "0.0.0.0" the server
 * will listen on all interfaces.
 * Returns 0 on success, -1 on failure.
 */
int nm_network_init(const char *bind_ip, uint16_t client_port, uint16_t storage_port);

/* Run the accept loop. This function blocks until the listen socket is
 * closed (for example via nm_network_shutdown triggered by SIGINT).
 * Returns 0 on clean exit, -1 on error.
 */
int nm_network_run(void);

/* Shutdown the network subsystem (close listen socket, signal accept to stop).
 * Safe to call from a signal handler.
 */
void nm_network_shutdown(void);


#endif /* NM_NETWORK_H */
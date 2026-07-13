/*
 * nm_heartbeat.h
 *
 * Background heartbeat thread that periodically pings all registered Storage
 * Servers. Unreachable SSs are marked inactive; they are skipped for future
 * redirects until they re-register or respond again on the next cycle.
 */

#ifndef NM_HEARTBEAT_H
#define NM_HEARTBEAT_H

/* Start the heartbeat background thread.
 * Call after nm_network_init() succeeds.
 * Safe to call multiple times (no-op after first). */
void nm_heartbeat_start(void);

/* Signal the heartbeat thread to stop and join it.
 * Call from nm_network_shutdown(). */
void nm_heartbeat_stop(void);

#endif /* NM_HEARTBEAT_H */

#ifndef NM_LOG_H
#define NM_LOG_H

#include "libraries.h"
#include "../../common/include/protocol_common.h"


/* Event type labels used in logs */
typedef enum {
    LOG_CLIENT_REGISTER,
    LOG_SS_REGISTER,
    LOG_CLIENT_REQUEST,
    LOG_SS_REQUEST,
    LOG_SS_RESPONSE,
    LOG_CLIENT_RESPONSE,
    LOG_ERROR
} nm_log_event_t;

/* Initialize logging (optional file_path). If file_path is NULL, logs go to stdout/stderr only. */
void nm_log_init(const char *file_path);
void nm_log_shutdown(void);

/* Core logger. Thread-safe. Uses strftime for timestamp. */
void nm_log_event(nm_log_event_t type, const char *fmt, ...);

/* Convenience for logging a ProtocolMessage */
void nm_log_packet(nm_log_event_t type, const char *direction, const ProtocolMessage *pm);

/* Convenience for logging errno-based failures */
void nm_log_errno(const char *syscall_name, const char *fmt, ...);


#endif /* NM_LOG_H */

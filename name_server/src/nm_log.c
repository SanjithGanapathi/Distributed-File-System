#include "../include/nm_log.h"
#include <sys/time.h>
#include <stdarg.h>
#include <errno.h>

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log_file = NULL;

static const char *event_label(nm_log_event_t t) {
    switch (t) {
        case LOG_CLIENT_REGISTER: return "client register";
        case LOG_SS_REGISTER:     return "ss register";
        case LOG_CLIENT_REQUEST:  return "client request";
        case LOG_SS_REQUEST:      return "ss request";
        case LOG_SS_RESPONSE:     return "ss response";
        case LOG_CLIENT_RESPONSE: return "client response";
        case LOG_ERROR:           return "error";
        default:                  return "event";
    }
}

static void now_ts(char *buf, size_t len) {
    struct timeval tv; gettimeofday(&tv, NULL);
    struct tm tmv; localtime_r(&tv.tv_sec, &tmv);
    char ts[64]; strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    snprintf(buf, len, "%s.%03ld", ts, tv.tv_usec / 1000);
}

void nm_log_init(const char *file_path) {
    pthread_mutex_lock(&g_log_lock);
    if (file_path && !g_log_file) {
        g_log_file = fopen(file_path, "a");
        if (g_log_file) setvbuf(g_log_file, NULL, _IOLBF, 0);
    }
    pthread_mutex_unlock(&g_log_lock);
}

void nm_log_shutdown(void) {
    pthread_mutex_lock(&g_log_lock);
    if (g_log_file) { fclose(g_log_file); g_log_file = NULL; }
    pthread_mutex_unlock(&g_log_lock);
}

void nm_log_event(nm_log_event_t type, const char *fmt, ...) {
    char tbuf[80]; now_ts(tbuf, sizeof(tbuf));
    const char *label = event_label(type);

    va_list ap;
    va_start(ap, fmt);

    pthread_mutex_lock(&g_log_lock);
    fprintf(stderr, "[%s] %s: ", label, tbuf);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    if (g_log_file) {
        va_list ap2; va_copy(ap2, ap);
        fprintf(g_log_file, "[%s] %s: ", label, tbuf);
        vfprintf(g_log_file, fmt, ap2);
        fputc('\n', g_log_file);
        fflush(g_log_file);
        va_end(ap2);
    }
    pthread_mutex_unlock(&g_log_lock);

    va_end(ap);
}

void nm_log_packet(nm_log_event_t type, const char *direction, const ProtocolMessage *pm) {
    if (!pm) return;
    nm_log_event(type, "%s type=%s sender=%s target=%s len=%d payload='%s'",
                 direction ? direction : "",
                 message_type_str(pm->type),
                 role_str(pm->sender),
                 role_str(pm->target),
                 pm->payload_length,
                 pm->payload ? pm->payload : "");
}

void nm_log_errno(const char *syscall_name, const char *fmt, ...) {
    int err = errno;
    char msg[256] = {0};
    if (fmt) {
        va_list ap; va_start(ap, fmt);
        vsnprintf(msg, sizeof(msg), fmt, ap);
        va_end(ap);
    }
    nm_log_event(LOG_ERROR, "syscall=%s errno=%d (%s) %s",
                 syscall_name ? syscall_name : "?", err, strerror(err), msg);
}

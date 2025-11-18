#include "../include/nm_log.h"
#include <sys/time.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <ctype.h>
#include <string.h>
#include <sys/stat.h>
#include <stdio.h>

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

static void to_event_label(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = '\0';
    if (!in) return;
    size_t j = 0; for (size_t i = 0; in[i] && j + 1 < cap; ++i) {
        char c = in[i];
        if (c == ' ') c = '_';
        out[j++] = (char)toupper((unsigned char)c);
    }
    out[j] = '\0';
}

static void ensure_parent_dir(const char *path) {
    if (!path) return;
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    char dir[512]; size_t dl = (size_t)(slash - path);
    if (dl >= sizeof(dir)) dl = sizeof(dir) - 1;
    memcpy(dir, path, dl); dir[dl] = '\0';
    struct stat st;
    if (stat(dir, &st) == 0) return;
    (void)mkdir(dir, 0755);
}

void nm_log_init(const char *file_path) {
    pthread_mutex_lock(&g_log_lock);
    if (!g_log_file) {
        const char *path = file_path ? file_path : "logs/nm.log";
        ensure_parent_dir(path);
        g_log_file = fopen(path, "a");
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
    const char *lvl = (type == LOG_ERROR) ? "ERROR" : "INFO";
    char evbuf[64]; to_event_label(event_label(type), evbuf, sizeof(evbuf));

    char details[1024]; details[0] = '\0';
    if (fmt) {
        va_list ap; va_start(ap, fmt);
        vsnprintf(details, sizeof(details), fmt, ap);
        va_end(ap);
    }

    int pid = (int)getpid();
    pthread_mutex_lock(&g_log_lock);
    fprintf(stderr, "%s [NM][pid=%d] %s %s%s%s\n",
            tbuf, pid, lvl, evbuf,
            details[0] ? " " : "",
            details[0] ? details : "");
    if (g_log_file) {
        fprintf(g_log_file, "%s [NM][pid=%d] %s %s%s%s\n",
                tbuf, pid, lvl, evbuf,
                details[0] ? " " : "",
                details[0] ? details : "");
        fflush(g_log_file);
    }
    pthread_mutex_unlock(&g_log_lock);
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

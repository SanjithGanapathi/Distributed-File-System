#define _POSIX_C_SOURCE 200809L
#include "log_common.h"
#include <time.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

static FILE *g_log = NULL;
static char g_role[8] = "";
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;

static void ts_now(char *buf, size_t cap) {
    if (!buf || cap == 0) return;
    time_t t = time(NULL);
    struct tm tmv;
#if defined(_POSIX_THREAD_SAFE_FUNCTIONS)
    localtime_r(&t, &tmv);
    strftime(buf, cap, "%Y-%m-%d %H:%M:%S", &tmv);
#else
    struct tm *ptm = localtime(&t);
    if (ptm) strftime(buf, cap, "%Y-%m-%d %H:%M:%S", ptm);
    else strncpy(buf, "1970-01-01 00:00:00", cap);
#endif
}

int log_init(const char *role, const char *file_path) {
    if (role) {
        strncpy(g_role, role, sizeof(g_role)-1);
        g_role[sizeof(g_role)-1] = '\0';
    }
    if (file_path && file_path[0]) {
        g_log = fopen(file_path, "a");
        if (!g_log) return -1;
        setvbuf(g_log, NULL, _IOLBF, 0);
    }
    return 0;
}

void log_close(void) {
    if (g_log) { fclose(g_log); g_log = NULL; }
}

static void log_emit(const char *level, const char *event, const char *details) {
    pthread_mutex_lock(&g_log_mutex);
    char ts[32]; ts_now(ts, sizeof(ts));
    int pid = (int)getpid();
    if (!event) event = "";
    if (!details) details = "";

    if (g_log) {
        fprintf(g_log, "%s [%s][pid=%d] %s %s%s%s\n",
                ts, g_role, pid, level, event,
                (details[0] ? " " : ""), (details[0] ? details : ""));
    }
    fprintf(stdout, "%s [%s][pid=%d] %s %s%s%s\n",
            ts, g_role, pid, level, event,
            (details[0] ? " " : ""), (details[0] ? details : ""));
    pthread_mutex_unlock(&g_log_mutex);
}

void log_info(const char *event, const char *details) { log_emit("INFO", event, details); }
void log_error(const char *event, const char *details) { log_emit("ERROR", event, details); }

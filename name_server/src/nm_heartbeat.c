/*
 * nm_heartbeat.c
 *
 * feat: Background thread that pings all registered Storage Servers every
 * HEARTBEAT_INTERVAL_S seconds. Unreachable SSs are marked inactive via
 * storage_mark_inactive(). When a previously-inactive SS responds again it
 * is automatically re-activated.
 */

#define _POSIX_C_SOURCE 200112L
#include "../include/nm_heartbeat.h"
#include "../include/nm_storage.h"
#include "../include/nm_log.h"

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <stdio.h>

#define HEARTBEAT_INTERVAL_S 5

static pthread_t        g_hb_thread;
static atomic_int       g_hb_running  = 0;
static atomic_int       g_hb_started  = 0;

static void *heartbeat_loop(void *arg) {
    (void)arg;
    nm_log_event(LOG_SS_REGISTER, "heartbeat: thread started (interval=%ds)",
                 HEARTBEAT_INTERVAL_S);
    fprintf(stderr, "[heartbeat] thread started, interval=%ds\n",
            HEARTBEAT_INTERVAL_S);

    while (atomic_load(&g_hb_running)) {
        /* Sleep in 1-second chunks so stop() is responsive */
        for (int i = 0; i < HEARTBEAT_INTERVAL_S; ++i) {
            if (!atomic_load(&g_hb_running)) break;
            struct timespec ts = { .tv_sec = 1, .tv_nsec = 0 };
            nanosleep(&ts, NULL);
        }
        if (!atomic_load(&g_hb_running)) break;

        storage_ping_all();
    }

    nm_log_event(LOG_SS_REGISTER, "heartbeat: thread exiting");
    return NULL;
}

void nm_heartbeat_start(void) {
    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_hb_started, &expected, 1)) {
        return; /* already started */
    }
    atomic_store(&g_hb_running, 1);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_JOINABLE);
    if (pthread_create(&g_hb_thread, &attr, heartbeat_loop, NULL) != 0) {
        perror("heartbeat pthread_create");
        atomic_store(&g_hb_running, 0);
        atomic_store(&g_hb_started, 0);
    }
    pthread_attr_destroy(&attr);
}

void nm_heartbeat_stop(void) {
    if (!atomic_load(&g_hb_started)) return;
    atomic_store(&g_hb_running, 0);
    pthread_join(g_hb_thread, NULL);
    atomic_store(&g_hb_started, 0);
}

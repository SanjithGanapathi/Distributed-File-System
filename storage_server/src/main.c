#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "ss_register.h"
#include "log_common.h"
#include "ss_control.h"
#include "ss_client.h"
#include "ss_meta.h"

#include <pthread.h>

#include <sys/stat.h>
#include <sys/types.h>

static uint16_t to_u16(const char *s, uint16_t defv) {
    if (!s) return defv;
    char *endp = NULL; long v = strtol(s, &endp, 10);
    if (!endp || *endp) return defv;
    if (v < 0 || v > 65535) return defv;
    return (uint16_t)v;
}

static void ensure_dir(const char *path) {
    if (!path) return;
    struct stat st;
    if (stat(path, &st) == 0) return; // exists
    (void)mkdir(path, 0755);
}

typedef struct { uint16_t port; char root[512]; } ClientThreadArg;

static void* client_server_thread(void *vp) {
    ClientThreadArg *cta = (ClientThreadArg*)vp;
    if (cta) {
        ss_client_server_run(cta->port, cta->root);
        free(cta);
    }
    return NULL;
}

int main(int argc, char **argv) {
    // Simplified args: nm_host nm_port ss_nm_port storage_root [client_port]
    const char *nm_host = (argc > 1 ? argv[1] : "127.0.0.1");
    uint16_t nm_port = to_u16(argc > 2 ? argv[2] : "5000", 5000);
    uint16_t ss_nm_port = to_u16(argc > 3 ? argv[3] : "7001", 7001);
    const char *storage_root = (argc > 4 ? argv[4] : "storage");
    uint16_t ss_client_port = to_u16(argc > 5 ? argv[5] : "0", 0);

    // Logs: role=SS, to storage_server/logs/ss.log (best effort)
    log_init("SS", "logs/ss.log");

    // ss_ip = "auto" (SS will advertise a routable IPv4); include client_port if provided (>0)
    int rc = ss_register_with_nm(nm_host, nm_port, "auto", ss_nm_port, ss_client_port, storage_root);
    if (rc != 0) {
        log_error("BOOT", "register with NM failed");
        log_close();
        return 1;
    }

    ensure_dir(storage_root);
    if (ss_meta_upgrade_all(storage_root, NULL) != 0) {
        log_error("BOOT", "metadata upgrade failed");
    } else {
        log_info("BOOT", "metadata upgrade complete");
    }
    if (ss_client_port > 0) {
        ClientThreadArg *cta = (ClientThreadArg*)malloc(sizeof(*cta));
        if (cta) {
            cta->port = ss_client_port;
            strncpy(cta->root, storage_root, sizeof(cta->root)-1);
            cta->root[sizeof(cta->root)-1] = '\0';
            pthread_t th;
            if (pthread_create(&th, NULL, client_server_thread, (void*)cta) == 0) {
                pthread_detach(th);
                log_info("BOOT", "client server starting");
            } else {
                free(cta);
                log_error("BOOT", "client server thread failed");
            }
        }
    }
    log_info("BOOT", "registration succeeded, starting control server");
    ss_control_server_run(ss_nm_port, storage_root);
    log_close();
    return 0;
}

#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "ss_register.h"
#include "log_common.h"

static uint16_t to_u16(const char *s, uint16_t defv) {
    if (!s) return defv;
    char *endp = NULL; long v = strtol(s, &endp, 10);
    if (!endp || *endp) return defv;
    if (v < 0 || v > 65535) return defv;
    return (uint16_t)v;
}

int main(int argc, char **argv) {
    // Minimal arg parsing: nm_host nm_port ss_ip ss_nm_port ss_client_port storage_root
    const char *nm_host = (argc > 1 ? argv[1] : "127.0.0.1");
    uint16_t nm_port = to_u16(argc > 2 ? argv[2] : "5000", 5000);
    const char *ss_ip = (argc > 3 ? argv[3] : "127.0.0.1");
    uint16_t ss_nm_port = to_u16(argc > 4 ? argv[4] : "7001", 7001);
    uint16_t ss_client_port = to_u16(argc > 5 ? argv[5] : "7002", 7002);
    const char *storage_root = (argc > 6 ? argv[6] : "storage");

    // Logs: role=SS, to storage_server/logs/ss.log (best effort)
    log_init("SS", "logs/ss.log");

    int rc = ss_register_with_nm(nm_host, nm_port, ss_ip, ss_nm_port, ss_client_port, storage_root);
    if (rc != 0) {
        log_error("BOOT", "register with NM failed");
        log_close();
        return 1;
    }

    log_info("BOOT", "registration succeeded");
    log_close();
    return 0;
}

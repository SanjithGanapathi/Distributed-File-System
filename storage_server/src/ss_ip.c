#define _POSIX_C_SOURCE 200112L
#include "ss_ip.h"

#include <string.h>
#include <stdio.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

int ss_pick_ipv4_for_target(const char *target_host, uint16_t target_port,
                            char *out, size_t cap) {
    if (!target_host || !out || cap == 0) return -1;

    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)target_port);

    struct addrinfo hints; memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;      // IPv4 only
    hints.ai_socktype = SOCK_DGRAM; // UDP socket is fine for getsockname trick

    struct addrinfo *res = NULL, *rp = NULL;
    if (getaddrinfo(target_host, port_str, &hints, &res) != 0 || !res) return -1;

    int rc = -1;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        int s = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) continue;
        if (connect(s, rp->ai_addr, rp->ai_addrlen) == 0) {
            struct sockaddr_in sin; socklen_t slen = sizeof(sin);
            if (getsockname(s, (struct sockaddr*)&sin, &slen) == 0) {
                if (inet_ntop(AF_INET, &sin.sin_addr, out, (socklen_t)cap)) {
                    rc = 0;
                    close(s);
                    break;
                }
            }
        }
        close(s);
    }

    if (res) freeaddrinfo(res);
    return rc;
}

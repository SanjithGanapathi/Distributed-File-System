#define _POSIX_C_SOURCE 200112L
#include "ss_net.h"
#include <stdio.h>
#include <string.h>

int ss_net_init(void) { return 0; }
void ss_net_cleanup(void) {}

void ss_net_close(ss_sock_t s) { close(s); }

int ss_tcp_connect(const char *host, uint16_t port, ss_sock_t *out_sock) {
    if (!host || !out_sock) return -1;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints; memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;

    struct addrinfo *res = NULL, *rp = NULL;
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0 || !res) return -1;

    int ok = -1;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        ss_sock_t s = (ss_sock_t)socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) continue;
        if (connect(s, rp->ai_addr, rp->ai_addrlen) < 0) {
            ss_net_close(s);
            continue;
        }
        *out_sock = s;
        ok = 0;
        break;
    }

    if (res) freeaddrinfo(res);
    return ok;
}

int ss_send_all(ss_sock_t s, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(s, data + sent, len - sent, 0);
        if (n < 0) return -1;
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

int ss_send_line(ss_sock_t s, const char *line) {
    if (!line) return -1;
    size_t len = strlen(line);
    if (len > 0 && line[len - 1] == '\n') {
        return ss_send_all(s, line, len);
    }
    if (ss_send_all(s, line, len) != 0) return -1;
    const char nl = '\n';
    return ss_send_all(s, &nl, 1);
}

int ss_recv_line(ss_sock_t s, char *buf, size_t maxlen) {
    if (!buf || maxlen == 0) return -1;
    size_t i = 0;
    for (;;) {
        char c;
        ssize_t r = recv(s, &c, 1, 0);
        if (r < 0) return -1;
        if (r == 0) {
            if (i == 0) return 0;
            break;
        }
        if (c == '\n') break;
        if (i + 1 < maxlen) buf[i++] = c;
    }
    if (i > 0 && buf[i - 1] == '\r') i--;
    buf[i] = '\0';
    return (int)i;
}

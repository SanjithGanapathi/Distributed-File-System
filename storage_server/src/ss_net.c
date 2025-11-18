#define _POSIX_C_SOURCE 200112L
#include "ss_net.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include "log_common.h"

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
    if (gai != 0 || !res) {
        char d[128]; snprintf(d, sizeof(d), "host=%s port=%s err=%s", host, port_str, gai_strerror(gai));
        log_error("NET_GAI", d);
        return -1;
    }

    int ok = -1;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        ss_sock_t s = (ss_sock_t)socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) {
            char d[128]; snprintf(d, sizeof(d), "socket fam=%d errno=%d:%s", rp->ai_family, errno, strerror(errno));
            log_error("NET_SOCKET", d);
            continue;
        }
        char ip[64] = "?";
        if (rp->ai_family == AF_INET) {
            struct sockaddr_in *si = (struct sockaddr_in*)rp->ai_addr;
            inet_ntop(AF_INET, &si->sin_addr, ip, sizeof(ip));
        } else if (rp->ai_family == AF_INET6) {
            struct sockaddr_in6 *si6 = (struct sockaddr_in6*)rp->ai_addr;
            inet_ntop(AF_INET6, &si6->sin6_addr, ip, sizeof(ip));
        }
        char dtry[160]; snprintf(dtry, sizeof(dtry), "try host=%s port=%s addr=%s fam=%d", host, port_str, ip, rp->ai_family);
        log_info("NET_CONNECT_TRY", dtry);
        if (connect(s, rp->ai_addr, rp->ai_addrlen) < 0) {
            char derr[192]; snprintf(derr, sizeof(derr), "addr=%s errno=%d:%s", ip, errno, strerror(errno));
            log_error("NET_CONNECT_FAIL", derr);
            ss_net_close(s);
            continue;
        }
        *out_sock = s;
        ok = 0;
        char dok[160]; snprintf(dok, sizeof(dok), "ok addr=%s", ip);
        log_info("NET_CONNECT_OK", dok);
        break;
    }

    if (res) freeaddrinfo(res);
    return ok;
}

int ss_tcp_listen(uint16_t port, int backlog, ss_sock_t *out_listen_sock) {
    if (!out_listen_sock) return -1;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);

    struct addrinfo hints; memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_INET; // bind IPv4 only to avoid v6-only listeners
    hints.ai_flags = AI_PASSIVE;

    struct addrinfo *res = NULL, *rp = NULL;
    int gai = getaddrinfo(NULL, port_str, &hints, &res);
    if (gai != 0 || !res) {
        char d[128]; snprintf(d, sizeof(d), "port=%s err=%s", port_str, gai_strerror(gai));
        log_error("NET_LISTEN_GAI", d);
        return -1;
    }

    int ok = -1;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        ss_sock_t s = (ss_sock_t)socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
        if (s < 0) { char de[96]; snprintf(de, sizeof(de), "socket errno=%d:%s", errno, strerror(errno)); log_error("NET_LISTEN_SOCKET", de); continue; }
        int yes = 1; (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (bind(s, rp->ai_addr, rp->ai_addrlen) < 0) { char de[96]; snprintf(de, sizeof(de), "bind errno=%d:%s", errno, strerror(errno)); log_error("NET_BIND_FAIL", de); ss_net_close(s); continue; }
        if (listen(s, backlog > 0 ? backlog : 16) < 0) { char de[96]; snprintf(de, sizeof(de), "listen errno=%d:%s", errno, strerror(errno)); log_error("NET_LISTEN_FAIL", de); ss_net_close(s); continue; }
        *out_listen_sock = s;
        ok = 0;
        char d[96]; snprintf(d, sizeof(d), "listening port=%s", port_str);
        log_info("NET_LISTEN_OK", d);
        break;
    }
    if (res) freeaddrinfo(res);
    return ok;
}

int ss_tcp_accept(ss_sock_t listen_sock, ss_sock_t *out_sock, char *peer_ip, size_t ip_cap, uint16_t *peer_port) {
    if (!out_sock) return -1;
    struct sockaddr_storage ss; socklen_t slen = sizeof(ss);
    int s = accept(listen_sock, (struct sockaddr*)&ss, &slen);
    if (s < 0) { char de[96]; snprintf(de, sizeof(de), "accept errno=%d:%s", errno, strerror(errno)); log_error("NET_ACCEPT_FAIL", de); return -1; }
    if (peer_ip && ip_cap > 0) {
        void *addr = NULL; unsigned short port = 0;
        if (ss.ss_family == AF_INET) {
            struct sockaddr_in *si = (struct sockaddr_in*)&ss;
            addr = &si->sin_addr; port = ntohs(si->sin_port);
            inet_ntop(AF_INET, addr, peer_ip, (socklen_t)ip_cap);
        } else if (ss.ss_family == AF_INET6) {
            struct sockaddr_in6 *si6 = (struct sockaddr_in6*)&ss;
            addr = &si6->sin6_addr; port = ntohs(si6->sin6_port);
            inet_ntop(AF_INET6, addr, peer_ip, (socklen_t)ip_cap);
        } else {
            strncpy(peer_ip, "?", ip_cap > 0 ? ip_cap : 0);
        }
        if (peer_port) *peer_port = (uint16_t)port;
    }
    *out_sock = s;
    return 0;
}

int ss_send_all(ss_sock_t s, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(s, data + sent, len - sent, 0);
        if (n < 0) { char de[96]; snprintf(de, sizeof(de), "send errno=%d:%s", errno, strerror(errno)); log_error("NET_SEND_FAIL", de); return -1; }
        if (n == 0) { log_error("NET_SEND_FAIL", "send returned 0"); return -1; }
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
        if (r < 0) { char de[96]; snprintf(de, sizeof(de), "recv errno=%d:%s", errno, strerror(errno)); log_error("NET_RECV_FAIL", de); return -1; }
        if (r == 0) {
            if (i == 0) { log_info("NET_RECV_EOF", "peer closed"); return 0; }
            break;
        }
        if (c == '\n') break;
        if (i + 1 < maxlen) buf[i++] = c;
    }
    if (i > 0 && buf[i - 1] == '\r') i--;
    buf[i] = '\0';
    return (int)i;
}

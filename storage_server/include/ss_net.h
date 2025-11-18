#ifndef SS_NET_H
#define SS_NET_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif

#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <stdint.h>
#include <stddef.h>

typedef int ss_sock_t;

int ss_net_init(void);
void ss_net_cleanup(void);
int ss_tcp_connect(const char *host, uint16_t port, ss_sock_t *out_sock);
int ss_tcp_listen(uint16_t port, int backlog, ss_sock_t *out_listen_sock);
int ss_tcp_accept(ss_sock_t listen_sock, ss_sock_t *out_sock, char *peer_ip, size_t ip_cap, uint16_t *peer_port);
int ss_send_all(ss_sock_t s, const char *data, size_t len);
int ss_send_line(ss_sock_t s, const char *line);
int ss_recv_line(ss_sock_t s, char *buf, size_t maxlen);
void ss_net_close(ss_sock_t s);

#endif // SS_NET_H

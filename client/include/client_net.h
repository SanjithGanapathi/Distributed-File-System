#ifndef CLIENT_NET_H
#define CLIENT_NET_H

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

typedef int sock_t;

int net_init(void);
void net_cleanup(void);
int tcp_connect(const char *host, uint16_t port, sock_t *out_sock);
int send_all(sock_t s, const char *data, size_t len);
int send_line(sock_t s, const char *line);
int recv_line(sock_t s, char *buf, size_t maxlen);
void net_close(sock_t s);

#endif // CLIENT_NET_H

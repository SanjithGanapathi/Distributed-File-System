#ifndef NET_COMMON_H
#define NET_COMMON_H

#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>
typedef int sock_t;

#include <stdint.h>
#include <stddef.h>

int net_init(void);
void net_cleanup(void);
int tcp_connect(const char *host, uint16_t port, sock_t *out_sock);
int send_all(sock_t s, const char *data, size_t len);
int send_line(sock_t s, const char *line);
int recv_line(sock_t s, char *buf, size_t maxlen);
void net_close(sock_t s);

#endif // NET_COMMON_H

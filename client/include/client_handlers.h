#ifndef CLIENT_HANDLERS_H
#define CLIENT_HANDLERS_H

#include "client_parser.h"
#include "client_net.h"

#define CLIENT_NOT_IMPL (-2)

int client_handle_command(const ClientCommand *cmd, sock_t sock);

#endif // CLIENT_HANDLERS_H

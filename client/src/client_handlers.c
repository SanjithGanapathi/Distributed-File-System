#include "client_handlers.h"

int client_handle_command(const ClientCommand *cmd, sock_t sock) {
    (void)sock; // unused for now
    if (!cmd) return -1;
    switch (cmd->type) {
        case CMD_VIEW:
        case CMD_READ:
        case CMD_CREATE:
        case CMD_WRITE:
        case CMD_UNDO:
        case CMD_INFO:
        case CMD_DELETE:
        case CMD_STREAM:
        case CMD_LIST:
        case CMD_ADDACCESS:
        case CMD_REMACCESS:
        case CMD_EXEC:
            return CLIENT_NOT_IMPL;
        case CMD_QUIT:
        case CMD_EMPTY:
            return 0;
        default:
            return -1;
    }
}

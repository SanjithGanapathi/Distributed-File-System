#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "protocol_common.h"
#include "client_net.h"
#include "client_parser.h"
#include "client_handlers.h"
#include "client_context.h"
#include "client_log.h"

static void trim_newline(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n-1] == '\n' || s[n-1] == '\r')) { s[--n] = '\0'; }
}

static int send_register(sock_t sock, const char *username) {
    ProtocolMessage msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = MSG_REGISTER;
    msg.sender = ROLE_CLIENT;
    msg.target = ROLE_NAME_SERVER;

    char payload[512];
    snprintf(payload, sizeof(payload), "username=%s", username);
    strncpy(msg.payload, payload, sizeof(msg.payload)-1);
    msg.payload_length = (int)strlen(msg.payload);

    char line[MAX_MSG_SIZE];
    serialize_message(&msg, line);
    return send_line(sock, line);
}

static int recv_and_print(sock_t sock) {
    char line[MAX_MSG_SIZE];
    int r = recv_line(sock, line, sizeof(line));
    if (r <= 0) return r;
    ProtocolMessage m; memset(&m, 0, sizeof(m));
    if (deserialize_message(line, &m) != 0) {
        printf("Received: %s\n", line);
        return 1;
    }
    printf("<-%s %s %s | len=%d | %s\n",
           message_type_str(m.type),
           role_str(m.sender),
           role_str(m.target),
           m.payload_length,
           m.payload);
    return 1;
}

int main(int argc, char **argv) {
    const char *host = "127.0.0.1";
    uint16_t port = 5000;

    if (argc >= 2) host = argv[1];
    if (argc >= 3) port = (uint16_t)atoi(argv[2]);

    if (net_init() != 0) {
        fprintf(stderr, "net init failed\n");
        return 1;
    }

    char username[128];
    printf("Username: ");
    if (!fgets(username, sizeof(username), stdin)) {
        fprintf(stderr, "no username\n");
        net_cleanup();
        return 1;
    }
    trim_newline(username);
    client_set_username(username);
    client_log_init("client.log");

    sock_t s;
    if (tcp_connect(host, port, &s) != 0) {
        fprintf(stderr, "connect failed to %s:%u\n", host, (unsigned)port);
        net_cleanup();
        return 1;
    }
    printf("Connected to NM %s:%u\n", host, (unsigned)port);

    if (send_register(s, username) != 0) {
        fprintf(stderr, "send register failed\n");
        net_close(s);
        net_cleanup();
        return 1;
    }

    recv_and_print(s);

    char input[1024];
    for (;;) {
        printf("> ");
        if (!fgets(input, sizeof(input), stdin)) break;
        trim_newline(input);
        if (input[0] == '\0') continue;

        ClientCommand cmd; memset(&cmd, 0, sizeof(cmd));
        if (parse_client_command(input, &cmd) != 0) {
            printf("Parse error\n");
            continue;
        }
        if (cmd.type == CMD_QUIT) break;

        int h = client_handle_command(&cmd, s);
        if (h == CLIENT_NOT_IMPL) {
            printf("Not implemented\n");
            continue;
        }
        if (h < 0) {
            fprintf(stderr, "Handler error %d\n", h);
            continue;
        }
    }

    net_close(s);
    net_cleanup();
    client_log_close();
    return 0;
}

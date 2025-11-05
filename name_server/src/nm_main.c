/*
 * nm_main.c
 *
 * Small main program that initializes the network subsystem and runs the
 * accept loop. It accepts an optional command-line argument for client
 * listen port (default 9000). On SIGINT it performs a graceful shutdown.
 */

#include "../include/nm_network.h"
#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <string.h>

static void handle_sigint(int signum) {
    (void)signum;
    /* Trigger graceful shutdown */
    nm_network_shutdown();
}

int main(int argc, char **argv) {
    uint16_t client_port = 9000;
    const char *bind_ip = NULL;

    /* Argument handling:
     * - No args: listen on all interfaces, port 9000
     * - One arg:
     *     * If numeric -> treated as port (backwards compatible)
     *     * Otherwise treated as bind IP
     * - Two args: argv[1] = bind_ip, argv[2] = port
     */
    if (argc >= 2) {
        if (strspn(argv[1], "0123456789") == strlen(argv[1])) {
            long p = strtol(argv[1], NULL, 10);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid port '%s'\n", argv[1]);
                return EXIT_FAILURE;
            }
            client_port = (uint16_t)p;
        } else {
            bind_ip = argv[1];
        }
    }

    if (argc >= 3) {
        long p = strtol(argv[2], NULL, 10);
        if (p <= 0 || p > 65535) {
            fprintf(stderr, "Invalid port '%s'\n", argv[2]);
            return EXIT_FAILURE;
        }
        client_port = (uint16_t)p;
    }

    /* Install SIGINT handler */
    struct sigaction sa;
    sa.sa_handler = handle_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, NULL) != 0) {
        perror("sigaction");
        return EXIT_FAILURE;
    }

    if (nm_network_init(bind_ip, client_port) != 0) {
        if (bind_ip)
            fprintf(stderr, "Failed to initialize network on %s:%u\n", bind_ip, client_port);
        else
            fprintf(stderr, "Failed to initialize network on port %u\n", client_port);
        return EXIT_FAILURE;
    }

    if (bind_ip)
        printf("Name-server listening for clients on %s:%u\n", bind_ip, client_port);
    else
        printf("Name-server listening for clients on all interfaces (0.0.0.0):%u\n", client_port);
    fflush(stdout);

    /* Run the accept loop (blocks). Returns when nm_network_shutdown is called. */
    nm_network_run();

    /* Ensure shutdown performed */
    nm_network_shutdown();

    printf("Name-server exiting\n");
    return EXIT_SUCCESS;
}
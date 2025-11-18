#ifndef PROTOCOL_UTIL_H
#define PROTOCOL_UTIL_H

#include <stdint.h>
#include <stddef.h>

// Build SS REGISTER payload in the format:
// ip=<ip>;nm_port=<P1>;client_port=<P2>;files=<N>;f0=<name0>;f1=<name1>;...
// Returns 0 on success, -1 on overflow/invalid args.
int build_ss_register_payload(
    char *out, size_t cap,
    const char *ip,
    uint16_t nm_port,
    uint16_t client_port,
    const char *const files[], int file_count);

// Optional helper for NM (not required by SS): parse SS REGISTER payload.
// files is an array of fixed-size buffers [max_files][256].
// Returns 0 on success, -1 on parse error.
int parse_ss_register_payload(
    const char *payload,
    char *ip, size_t ip_cap,
    uint16_t *nm_port,
    uint16_t *client_port,
    char files[][256], int *file_count, int max_files);

#endif // PROTOCOL_UTIL_H

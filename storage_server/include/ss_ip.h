#ifndef SS_IP_H
#define SS_IP_H

#include <stdint.h>
#include <stddef.h>

// Determine a routable local IPv4 address to reach target_host:target_port.
// On success, writes the dotted-quad IP into out (cap bytes) and returns 0.
// On failure, returns -1 and leaves out untouched.
int ss_pick_ipv4_for_target(const char *target_host, uint16_t target_port,
                            char *out, size_t cap);

#endif // SS_IP_H

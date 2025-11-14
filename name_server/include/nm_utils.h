#ifndef NM_UTILS_H
#define NM_UTILS_H

#include "libraries.h"
#include "../../common/include/protocol_common.h"

void trim_trailing_whitespace(char *str);
char *skip_leading_whitespace(char *str);
int extract_payload_value(const char *payload, const char *key, char *out, size_t out_len);

#endif /* NM_UTILS_H */

#include "../include/nm_utils.h"

void trim_trailing_whitespace(char *str) {
    if (!str) return;
    size_t len = strlen(str);
    while (len > 0 && isspace((unsigned char)str[len - 1])) {
        str[--len] = '\0';
    }
}

char *skip_leading_whitespace(char *str) {
    if (!str) return NULL;
    while (*str && isspace((unsigned char)*str)) {
        ++str;
    }
    return str;
}

int extract_payload_value(const char *payload, const char *key, char *out, size_t out_len) {
    if (!payload || !key || !out || out_len == 0) return -1;

    char copy[MAX_PAYLOAD_SIZE];
    strncpy(copy, payload, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    char *saveptr = NULL;
    for (char *token = strtok_r(copy, ";", &saveptr);
         token != NULL;
         token = strtok_r(NULL, ";", &saveptr)) {
        token = skip_leading_whitespace(token);
        if (!token || *token == '\0') continue;
        char *eq = strchr(token, '=');
        if (!eq) continue;
        *eq = '\0';
        char *token_key = skip_leading_whitespace(token);
        char *value = skip_leading_whitespace(eq + 1);
        trim_trailing_whitespace(token_key);
        trim_trailing_whitespace(value);
        if (strcmp(token_key, key) == 0) {
            strncpy(out, value, out_len - 1);
            out[out_len - 1] = '\0';
            return 0;
        }
    }
    return -1;
}

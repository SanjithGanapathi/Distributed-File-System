#include "client_context.h"
#include <string.h>

static char g_user[128] = "";

void client_set_username(const char *u) {
    if (!u) { g_user[0] = '\0'; return; }
    strncpy(g_user, u, sizeof(g_user)-1);
    g_user[sizeof(g_user)-1] = '\0';
}

const char* client_get_username(void) {
    return g_user;
}

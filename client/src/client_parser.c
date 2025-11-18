#include "client_parser.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

static int ci_equal(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (tolower(ca) != tolower(cb)) return 0;
        ++a; ++b;
    }
    return *a == '\0' && *b == '\0';
}

int parse_client_command(const char *line, ClientCommand *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->type = CMD_UNKNOWN;
    if (!line) return -1;

    // make a mutable buffer
    char buf[512];
    safe_copy(buf, sizeof(buf), line);
    safe_copy(out->raw, sizeof(out->raw), line);

    // trim leading spaces
    char *p = buf;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '\0') { out->type = CMD_EMPTY; return 0; }

    // first token is command
    char *tok = strtok(p, " \t\r\n");
    if (!tok) { out->type = CMD_EMPTY; return 0; }

    // Normalize by comparing case-insensitively
    if (ci_equal(tok, "VIEW")) {
        out->type = CMD_VIEW;
        // parse flags like -a, -l, -al, -la
        for (;;) {
            char *f = strtok(NULL, " \t\r\n");
            if (!f) break;
            if (f[0] != '-') return -1; // VIEW has only flags
            for (size_t i = 1; f[i]; ++i) {
                if (f[i] == 'a' || f[i] == 'A') out->flags |= VIEW_FLAG_ALL;
                else if (f[i] == 'l' || f[i] == 'L') out->flags |= VIEW_FLAG_LONG;
                else return -1;
            }
        }
        return 0;
    }
    else if (ci_equal(tok, "READ")) {
        out->type = CMD_READ;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "CREATE")) {
        out->type = CMD_CREATE;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "WRITE")) {
        out->type = CMD_WRITE;
        char *fn = strtok(NULL, " \t\r\n");
        char *sn = strtok(NULL, " \t\r\n");
        if (!fn || !sn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        char *endp = NULL; long v = strtol(sn, &endp, 10);
        if (!endp || *endp != '\0') return -1;
        out->sentence_number = (int)v;
        return 0;
    }
    else if (ci_equal(tok, "UNDO")) {
        out->type = CMD_UNDO;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "INFO")) {
        out->type = CMD_INFO;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "DELETE")) {
        out->type = CMD_DELETE;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "STREAM")) {
        out->type = CMD_STREAM;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "LIST")) {
        out->type = CMD_LIST;
        return 0;
    }
    else if (ci_equal(tok, "ADDACCESS")) {
        out->type = CMD_ADDACCESS;
        char *flag = strtok(NULL, " \t\r\n");
        char *fn = strtok(NULL, " \t\r\n");
        char *user = strtok(NULL, " \t\r\n");
        if (!flag || !fn || !user) return -1;
        if (flag[0] != '-' || (flag[1] != 'R' && flag[1] != 'W') || flag[2] != '\0') return -1;
        out->access_perm = flag[1];
        safe_copy(out->filename, sizeof(out->filename), fn);
        safe_copy(out->username, sizeof(out->username), user);
        return 0;
    }
    else if (ci_equal(tok, "REMACCESS")) {
        out->type = CMD_REMACCESS;
        char *fn = strtok(NULL, " \t\r\n");
        char *user = strtok(NULL, " \t\r\n");
        if (!fn || !user) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        safe_copy(out->username, sizeof(out->username), user);
        return 0;
    }
    else if (ci_equal(tok, "EXEC")) {
        out->type = CMD_EXEC;
        char *fn = strtok(NULL, " \t\r\n");
        if (!fn) return -1;
        safe_copy(out->filename, sizeof(out->filename), fn);
        return 0;
    }
    else if (ci_equal(tok, "CLEAR") || ci_equal(tok, "CLS")) {
        out->type = CMD_CLEAR;
        return 0;
    }
    else if (ci_equal(tok, "QUIT") || ci_equal(tok, "EXIT")) {
        out->type = CMD_QUIT;
        return 0;
    }

    // unknown
    out->type = CMD_UNKNOWN;
    return -1;
}

#ifndef CLIENT_PARSER_H
#define CLIENT_PARSER_H

#include <stddef.h>

typedef enum {
    CMD_EMPTY = 0,
    CMD_VIEW,
    CMD_READ,
    CMD_CREATE,
    CMD_WRITE,
    CMD_UNDO,
    CMD_INFO,
    CMD_DELETE,
    CMD_STREAM,
    CMD_LIST,
    CMD_ADDACCESS,
    CMD_REMACCESS,
    CMD_EXEC,
    CMD_CLEAR,
    CMD_QUIT,
    CMD_UNKNOWN
} ClientCommandType;

// Flags for VIEW
#define VIEW_FLAG_ALL   0x01
#define VIEW_FLAG_LONG  0x02

typedef struct {
    ClientCommandType type;
    int flags;                 // for VIEW flags (-a, -l)
    char filename[256];
    char username[128];        // for access commands
    char access_perm;          // 'R' or 'W' for ADDACCESS
    int sentence_number;       // for WRITE
    char raw[512];             // original command line (optional)
} ClientCommand;

int parse_client_command(const char *line, ClientCommand *out);

#endif // CLIENT_PARSER_H

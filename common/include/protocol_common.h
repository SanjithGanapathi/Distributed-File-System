#ifndef PROTOCOL_COMMON_H
#define PROTOCOL_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PAYLOAD_SIZE 4096
#define MAX_MSG_SIZE 8192

// --------------------------------------------
// ENUMS for message types and roles
// --------------------------------------------
typedef enum {
    MSG_REGISTER,  // used by client to initiate connection with server
    MSG_REQUEST,    // client requests something - read or write operation
    MSG_RESPONSE,   // response by the server
    MSG_ACK,        // acknowledgement
    MSG_ERROR,      // error while handling request
    MSG_DATA,       // Data
    MSG_STOP        // STOP / end connection
} MessageType;

typedef enum {
    ROLE_CLIENT,
    ROLE_NAME_SERVER,
    ROLE_STORAGE_SERVER
} RoleType;

// --------------------------------------------
// Structure for a Protocol Message
// --------------------------------------------
typedef struct {
    MessageType type;
    RoleType sender;
    RoleType target;
    int payload_length;
    char payload[MAX_PAYLOAD_SIZE];
} ProtocolMessage;

// --------------------------------------------
// String helpers for enums (for readability)
// --------------------------------------------
static inline const char* message_type_str(MessageType type) {
    switch(type) {
        case MSG_REGISTER: return "REGISTER";
        case MSG_REQUEST:  return "REQUEST";
        case MSG_RESPONSE: return "RESPONSE";
        case MSG_ACK:      return "ACK";
        case MSG_ERROR:    return "ERROR";
        case MSG_DATA:     return "DATA";
        case MSG_STOP:     return "STOP";
        default:           return "UNKNOWN";
    }
}

static inline const char* role_str(RoleType role) {
    switch(role) {
        case ROLE_CLIENT:         return "CLIENT";
        case ROLE_NAME_SERVER:    return "NM";
        case ROLE_STORAGE_SERVER: return "SS";
        default:                  return "UNKNOWN";
    }
}

// --------------------------------------------
// Serialization: Convert struct -> string
// --------------------------------------------
static inline void serialize_message(const ProtocolMessage *msg, char *buffer) {
    snprintf(buffer, MAX_MSG_SIZE, "%s|%s|%s|%d|%s\n",
             message_type_str(msg->type),
             role_str(msg->sender),
             role_str(msg->target),
             msg->payload_length,
             msg->payload);
}

// --------------------------------------------
// Deserialization: Convert string -> struct
// --------------------------------------------
static inline int deserialize_message(const char *buffer, ProtocolMessage *msg) {
    char type_str[32], sender_str[32], target_str[32];
    int len = 0;

    if (sscanf(buffer, "%31[^|]|%31[^|]|%31[^|]|%d|", 
               type_str, sender_str, target_str, &msg->payload_length) != 4)
        return -1;

    const char *payload_start = strchr(buffer, '|');
    /* advance to the '|' before payload: three '|' separators precede the payload field */
    for (int i = 0; payload_start && i < 3; ++i)
        payload_start = strchr(payload_start + 1, '|');
    if (payload_start) {
        /* copy payload safely and ensure NUL-termination */
        strncpy(msg->payload, payload_start + 1, MAX_PAYLOAD_SIZE - 1);
        msg->payload[MAX_PAYLOAD_SIZE - 1] = '\0';
    } else {
        /* no payload found -> empty string */
        msg->payload[0] = '\0';
    }

    // Map type strings to enums
    if (strcmp(type_str, "REGISTER") == 0) msg->type = MSG_REGISTER;
    else if (strcmp(type_str, "REQUEST") == 0) msg->type = MSG_REQUEST;
    else if (strcmp(type_str, "RESPONSE") == 0) msg->type = MSG_RESPONSE;
    else if (strcmp(type_str, "ACK") == 0) msg->type = MSG_ACK;
    else if (strcmp(type_str, "ERROR") == 0) msg->type = MSG_ERROR;
    else if (strcmp(type_str, "DATA") == 0) msg->type = MSG_DATA;
    else if (strcmp(type_str, "STOP") == 0) msg->type = MSG_STOP;

    if (strcmp(sender_str, "CLIENT") == 0) msg->sender = ROLE_CLIENT;
    else if (strcmp(sender_str, "NM") == 0) msg->sender = ROLE_NAME_SERVER;
    else msg->sender = ROLE_STORAGE_SERVER;

    if (strcmp(target_str, "CLIENT") == 0) msg->target = ROLE_CLIENT;
    else if (strcmp(target_str, "NM") == 0) msg->target = ROLE_NAME_SERVER;
    else msg->target = ROLE_STORAGE_SERVER;

    return 0;
}

#endif


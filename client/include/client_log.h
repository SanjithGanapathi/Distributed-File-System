#ifndef CLIENT_LOG_H
#define CLIENT_LOG_H

int client_log_init(const char *file_path);
void client_log_close(void);
void client_log_info(const char *event, const char *details);
void client_log_error(const char *event, const char *details);

#endif // CLIENT_LOG_H

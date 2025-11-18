#ifndef LOG_COMMON_H
#define LOG_COMMON_H

#include <stdio.h>

int log_init(const char *role, const char *file_path);
void log_close(void);
void log_info(const char *event, const char *details);
void log_error(const char *event, const char *details);

#endif

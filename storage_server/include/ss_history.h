#ifndef SS_HISTORY_H
#define SS_HISTORY_H

#include <stddef.h>

int ss_history_init(void);
void ss_history_shutdown(void);

int ss_history_push(const char *filename, const char *data, size_t len);
int ss_history_pop(const char *filename, char **out_data, size_t *out_len);

#endif

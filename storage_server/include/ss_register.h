#ifndef SS_REGISTER_H
#define SS_REGISTER_H

#include <stdint.h>

int ss_collect_files(const char *root, char files[][256], int max_files, int *out_count);
int ss_register_with_nm(const char *nm_host, uint16_t nm_port,
                        const char *ss_ip, uint16_t ss_nm_port, uint16_t ss_client_port,
                        const char *storage_root);

#endif // SS_REGISTER_H

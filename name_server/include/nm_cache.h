#ifndef NM_CACHE_H
#define NM_CACHE_H

#include "libraries.h"

struct FileMetadata;

int nm_cache_init(size_t capacity);
void nm_cache_shutdown(void);

int nm_cache_resolve(const char *filename,
                     char *out_ip,
                     size_t out_ip_len,
                     int *out_client_port,
                     int *out_nm_port);

int nm_cache_check_permission(const char *filename,
                              const char *username,
                              int required_level,
                              int *allowed_out);

void nm_cache_update_acl(const char *filename);

void nm_cache_invalidate(const char *filename);
void nm_cache_clear(void);

#endif /* NM_CACHE_H */

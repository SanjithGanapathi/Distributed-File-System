#ifndef SS_META_H
#define SS_META_H

#include <stdint.h>

typedef struct {
    char owner[64];
    char rw_users[512];
    char ro_users[512];
    int enforce_acl;
    uint64_t version;
    long long created_at;
    long long updated_at;
} SSMeta;

int ss_meta_load(const char *root, const char *filename, SSMeta *out);
int ss_meta_save(const char *root, const char *filename, const SSMeta *in);
int ss_meta_delete(const char *root, const char *filename);
int ss_meta_touch_update(const char *root, const char *filename);
int ss_meta_init_if_missing(const char *root, const char *filename, const char *owner);

#endif

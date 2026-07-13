#ifndef SS_META_H
#define SS_META_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    char owner[64];
    char rw_users[512];
    char ro_users[512];
    int enforce_acl;
    uint64_t version;
    long long created_at;
    long long updated_at;
    /* Replication: replica SS NM-port endpoint (empty if not replicated) */
    char replica_ip[64];
    int  replica_nm_port;
} SSMeta;

int ss_meta_load(const char *root, const char *filename, SSMeta *out);
int ss_meta_save(const char *root, const char *filename, const SSMeta *in);
int ss_meta_delete(const char *root, const char *filename);
int ss_meta_touch_update(const char *root, const char *filename);
int ss_meta_init_if_missing(const char *root, const char *filename, const char *owner);
bool ss_meta_user_can_read(const SSMeta *meta, const char *user);
bool ss_meta_user_can_write(const SSMeta *meta, const char *user);
int ss_meta_upgrade_acl(const char *root, const char *filename, const char *owner_fallback);
int ss_meta_upgrade_all(const char *root, const char *owner_fallback);
int ss_meta_store_permission(const char *root, const char *filename, const char *user, int perm_level);
int ss_meta_remove_permission(const char *root, const char *filename, const char *user);

#endif

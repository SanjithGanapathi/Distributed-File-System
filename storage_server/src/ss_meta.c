#define _POSIX_C_SOURCE 200112L
#include "ss_meta.h"
#include "fs_constants.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <limits.h>
#include <ctype.h>
#include <dirent.h>

static int ensure_meta_dir(const char *root) {
    char dir[PATH_MAX];
    int n = snprintf(dir, sizeof(dir), "%s/%s", root, ".meta");
    if (n < 0 || (size_t)n >= sizeof(dir)) return -1;
    struct stat st;
    if (stat(dir, &st) == 0) {
        if (S_ISDIR(st.st_mode)) return 0;
        errno = ENOTDIR; return -1;
    }
    if (mkdir(dir, 0755) != 0) {
        if (errno == EEXIST) return 0;
        return -1;
    }
    return 0;
}

static int build_meta_path(char *out, size_t cap, const char *root, const char *name) {
    if (!out || cap == 0 || !root || !name) return -1;
    for (const char *p = name; *p; ++p) {
        if (*p == '/' || *p == '\\') return -1;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return -1;
    if (ensure_meta_dir(root) != 0) return -1;
    int n = snprintf(out, cap, "%s/.meta/%s.meta", root, name);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static void trim_token(char *s) {
    if (!s) return;
    char *start = s;
    while (*start && isspace((unsigned char)*start)) start++;
    char *end = start + strlen(start);
    while (end > start && isspace((unsigned char)*(end - 1))) --end;
    size_t len = (size_t)(end - start);
    if (start != s) memmove(s, start, len);
    s[len] = '\0';
}

static bool list_is_wildcard(const char *list) {
    return list && list[0] == '*' && list[1] == '\0';
}

static bool list_contains_user(const char *list, const char *user) {
    if (!list || !list[0] || !user || !user[0]) return false;
    if (list_is_wildcard(list)) return true;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", list);
    char *save = NULL;
    char *tok = strtok_r(buf, ",", &save);
    while (tok) {
        trim_token(tok);
        if (tok[0] && strcmp(tok, user) == 0) return true;
        tok = strtok_r(NULL, ",", &save);
    }
    return false;
}

static bool list_remove_user(char *list, size_t cap, const char *user) {
    if (!list || !list[0] || !user || !user[0]) return false;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", list);
    char rebuilt[512];
    rebuilt[0] = '\0';
    char *save = NULL;
    char *tok = strtok_r(buf, ",", &save);
    bool removed = false;
    while (tok) {
        trim_token(tok);
        if (tok[0] && strcmp(tok, user) == 0) {
            removed = true;
        } else if (tok[0]) {
            if (rebuilt[0]) strncat(rebuilt, ",", sizeof(rebuilt) - strlen(rebuilt) - 1);
            strncat(rebuilt, tok, sizeof(rebuilt) - strlen(rebuilt) - 1);
        }
        tok = strtok_r(NULL, ",", &save);
    }
    if (removed) {
        strncpy(list, rebuilt, cap - 1);
        list[cap - 1] = '\0';
    }
    return removed;
}

static bool list_append_user(char *list, size_t cap, const char *user) {
    if (!list || cap == 0 || !user || !user[0]) return false;
    if (list_contains_user(list, user)) return false;
    if (list_is_wildcard(list)) {
        list[0] = '\0';
    }
    size_t len = strlen(list);
    size_t need = strlen(user) + (len ? 1 : 0);
    if (len + need + 1 > cap) return false;
    if (len) {
        list[len] = ',';
        list[len + 1] = '\0';
        strncat(list, user, cap - strlen(list) - 1);
    } else {
        snprintf(list, cap, "%s", user);
    }
    return true;
}

static bool owner_unknown(const char *owner) {
    if (!owner || !owner[0]) return true;
    return strcasecmp(owner, "unknown") == 0;
}

static bool meta_apply_acl_defaults(SSMeta *m, const char *owner_fallback) {
    if (!m) return false;
    bool dirty = false;
    if (owner_unknown(m->owner) && owner_fallback && owner_fallback[0]) {
        snprintf(m->owner, sizeof(m->owner), "%s", owner_fallback);
        dirty = true;
    }
    if (!m->enforce_acl) {
        m->enforce_acl = 1;
        dirty = true;
    }
    if (list_is_wildcard(m->rw_users)) {
        m->rw_users[0] = '\0';
        dirty = true;
    }
    if (list_is_wildcard(m->ro_users)) {
        m->ro_users[0] = '\0';
        dirty = true;
    }
    if (m->owner[0]) {
        if (list_append_user(m->rw_users, sizeof(m->rw_users), m->owner)) dirty = true;
    }
    if (list_append_user(m->rw_users, sizeof(m->rw_users), GLOBAL_ACCESS_USER)) dirty = true;
    return dirty;
}

static void meta_defaults(SSMeta *m, const char *owner_opt) {
    memset(m, 0, sizeof(*m));
    snprintf(m->owner, sizeof(m->owner), "%s", owner_opt && owner_opt[0] ? owner_opt : "unknown");
    m->rw_users[0] = '\0';
    m->ro_users[0] = '\0';
    m->enforce_acl = 1;
    m->version = 1;
    time_t now = time(NULL);
    m->created_at = (long long)now;
    m->updated_at = (long long)now;
    (void)meta_apply_acl_defaults(m, owner_opt);
}

int ss_meta_load(const char *root, const char *filename, SSMeta *out) {
    if (!root || !filename || !out) return -1;
    char path[PATH_MAX];
    if (build_meta_path(path, sizeof(path), root, filename) != 0) {
        meta_defaults(out, NULL);
        return -1;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno == ENOENT) {
            meta_defaults(out, NULL);
            return -2; // not found
        }
        meta_defaults(out, NULL);
        return -1;
    }
    meta_defaults(out, NULL);
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        size_t L = strlen(line);
        while (L > 0 && (line[L-1] == '\n' || line[L-1] == '\r')) line[--L] = '\0';
        if (L == 0) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = line;
        char *val = eq + 1;
        // trim
        while (*key == ' ' || *key == '\t') key++;
        while (*val == ' ' || *val == '\t') val++;
        // assign
        if (strcmp(key, "owner") == 0) {
            snprintf(out->owner, sizeof(out->owner), "%s", val);
        } else if (strcmp(key, "rw_users") == 0) {
            snprintf(out->rw_users, sizeof(out->rw_users), "%s", val);
        } else if (strcmp(key, "ro_users") == 0) {
            snprintf(out->ro_users, sizeof(out->ro_users), "%s", val);
        } else if (strcmp(key, "enforce_acl") == 0) {
            out->enforce_acl = atoi(val) ? 1 : 0;
        } else if (strcmp(key, "version") == 0) {
            unsigned long long v = 0ULL; sscanf(val, "%llu", &v); out->version = (uint64_t)v;
        } else if (strcmp(key, "created_at") == 0) {
            long long t = 0LL; sscanf(val, "%lld", &t); out->created_at = t;
        } else if (strcmp(key, "updated_at") == 0) {
            long long t = 0LL; sscanf(val, "%lld", &t); out->updated_at = t;
        } else if (strcmp(key, "replica_ip") == 0) {
            snprintf(out->replica_ip, sizeof(out->replica_ip), "%s", val);
        } else if (strcmp(key, "replica_nm_port") == 0) {
            out->replica_nm_port = atoi(val);
        }
    }
    fclose(f);
    return 0;
}

static int write_all(FILE *f, const char *s) {
    if (!s) return 0;
    size_t n = strlen(s), off = 0;
    while (off < n) {
        size_t w = fwrite(s + off, 1, n - off, f);
        if (w == 0) return -1;
        off += w;
    }
    return 0;
}

int ss_meta_save(const char *root, const char *filename, const SSMeta *in) {
    if (!root || !filename || !in) return -1;
    char path[PATH_MAX];
    if (build_meta_path(path, sizeof(path), root, filename) != 0) return -1;
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n < 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    char buf[2048];
    int m = snprintf(buf, sizeof(buf),
                     "format=1\nowner=%s\nrw_users=%s\nro_users=%s\nenforce_acl=%d\nversion=%llu\ncreated_at=%lld\nupdated_at=%lld\nreplica_ip=%s\nreplica_nm_port=%d\n",
                     in->owner,
                     in->rw_users,
                     in->ro_users,
                     in->enforce_acl ? 1 : 0,
                     (unsigned long long)in->version,
                     (long long)in->created_at,
                     (long long)in->updated_at,
                     in->replica_ip,
                     in->replica_nm_port);
    if (m < 0 || (size_t)m >= sizeof(buf)) { fclose(f); unlink(tmp); return -1; }
    if (write_all(f, buf) != 0) { fclose(f); unlink(tmp); return -1; }
    fflush(f);
    int fd = fileno(f);
    if (fd >= 0) fsync(fd);
    fclose(f);
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

int ss_meta_delete(const char *root, const char *filename) {
    if (!root || !filename) return -1;
    char path[PATH_MAX];
    if (build_meta_path(path, sizeof(path), root, filename) != 0) return -1;
    if (unlink(path) != 0) {
        if (errno == ENOENT) return 0;
        return -1;
    }
    return 0;
}

int ss_meta_touch_update(const char *root, const char *filename) {
    SSMeta m;
    int rc = ss_meta_load(root, filename, &m);
    (void)rc; // -2 allowed, defaults prefilled
    m.version += 1;
    m.updated_at = (long long)time(NULL);
    return ss_meta_save(root, filename, &m);
}

int ss_meta_init_if_missing(const char *root, const char *filename, const char *owner) {
    SSMeta m;
    int rc = ss_meta_load(root, filename, &m);
    if (rc == 0) {
        if (meta_apply_acl_defaults(&m, owner)) {
            return ss_meta_save(root, filename, &m);
        }
        return 0;
    }
    meta_defaults(&m, owner);
    return ss_meta_save(root, filename, &m);
}

bool ss_meta_user_can_read(const SSMeta *meta, const char *user) {
    if (!meta) return false;
    if (owner_unknown(meta->owner)) return true;
    if (!user || !user[0]) return false;
    if (strcmp(user, GLOBAL_ACCESS_USER) == 0) return true;
    if (meta->owner[0] && strcmp(meta->owner, user) == 0) return true;
    if (!meta->enforce_acl) return true;
    if (list_is_wildcard(meta->rw_users) || list_is_wildcard(meta->ro_users)) return true;
    if (list_contains_user(meta->rw_users, user)) return true;
    if (list_contains_user(meta->ro_users, user)) return true;
    return false;
}

bool ss_meta_user_can_write(const SSMeta *meta, const char *user) {
    if (!meta) return false;
    if (owner_unknown(meta->owner)) return true;
    if (!user || !user[0]) return false;
    if (strcmp(user, GLOBAL_ACCESS_USER) == 0) return true;
    if (meta->owner[0] && strcmp(meta->owner, user) == 0) return true;
    if (!meta->enforce_acl) return true;
    if (list_is_wildcard(meta->rw_users)) return true;
    if (list_contains_user(meta->rw_users, user)) return true;
    return false;
}

int ss_meta_upgrade_acl(const char *root, const char *filename, const char *owner_fallback) {
    if (!root || !filename) return -1;
    SSMeta m;
    int rc = ss_meta_load(root, filename, &m);
    if (rc != 0 && rc != -2) return rc;
    if (meta_apply_acl_defaults(&m, owner_fallback)) {
        return ss_meta_save(root, filename, &m);
    }
    return 0;
}

int ss_meta_store_permission(const char *root, const char *filename, const char *user, int perm_level) {
    if (!root || !filename || !user || !*user) return -1;
    SSMeta meta;
    int rc = ss_meta_load(root, filename, &meta);
    if (rc != 0 && rc != -2) return rc;
    bool changed = false;
    if (perm_level >= 2) {
        if (list_remove_user(meta.ro_users, sizeof(meta.ro_users), user)) changed = true;
        if (list_append_user(meta.rw_users, sizeof(meta.rw_users), user)) changed = true;
    } else {
        if (list_remove_user(meta.rw_users, sizeof(meta.rw_users), user)) changed = true;
        if (list_append_user(meta.ro_users, sizeof(meta.ro_users), user)) changed = true;
    }
    if (!changed) return 0;
    meta.updated_at = (long long)time(NULL);
    return ss_meta_save(root, filename, &meta);
}

int ss_meta_remove_permission(const char *root, const char *filename, const char *user) {
    if (!root || !filename || !user || !*user) return -1;
    SSMeta meta;
    int rc = ss_meta_load(root, filename, &meta);
    if (rc != 0 && rc != -2) return rc;
    bool changed = false;
    if (list_remove_user(meta.rw_users, sizeof(meta.rw_users), user)) changed = true;
    if (list_remove_user(meta.ro_users, sizeof(meta.ro_users), user)) changed = true;
    if (!changed) return 0;
    meta.updated_at = (long long)time(NULL);
    return ss_meta_save(root, filename, &meta);
}

int ss_meta_upgrade_all(const char *root, const char *owner_fallback) {
    if (!root) return -1;
    char meta_dir[PATH_MAX];
    int n = snprintf(meta_dir, sizeof(meta_dir), "%s/.meta", root);
    if (n < 0 || (size_t)n >= sizeof(meta_dir)) return -1;
    DIR *d = opendir(meta_dir);
    if (!d) {
        return 0; // nothing to upgrade
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *name = de->d_name;
        if (!name || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        size_t len = strlen(name);
        const char *suffix = ".meta";
        size_t slen = strlen(suffix);
        if (len <= slen) continue;
        if (strcmp(name + len - slen, suffix) != 0) continue;
        char base[256];
        size_t base_len = len - slen;
        if (base_len >= sizeof(base)) continue;
        memcpy(base, name, base_len);
        base[base_len] = '\0';
        (void)ss_meta_upgrade_acl(root, base, owner_fallback);
    }
    closedir(d);
    return 0;
}

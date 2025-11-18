#ifndef SS_LOCKS_H
#define SS_LOCKS_H

#include <stdint.h>

int ss_locks_init(void);
void ss_locks_shutdown(void);

int ss_lock_write_acquire(const char *filename, int sentence_no, uint64_t owner_id, int timeout_ms);
int ss_lock_write_release(const char *filename, int sentence_no, uint64_t owner_id);
void ss_lock_release_all(uint64_t owner_id);

int ss_lock_file_acquire(const char *filename, uint64_t owner_id, int timeout_ms);
int ss_lock_file_release(const char *filename, uint64_t owner_id);

int ss_lock_commit_acquire(const char *filename, uint64_t owner_id, int timeout_ms);
int ss_lock_commit_release(const char *filename, uint64_t owner_id);

#endif // SS_LOCKS_H

/* runtime/sys/fs.h: filesystem calls libuv does not wrap directly. Returns 0 or negative UV_E*. */
#ifndef MS_RUNTIME_SYS_FS_H
#define MS_RUNTIME_SYS_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int ms_sys_fs_set_times(const char *path, int64_t accessed_seconds, int64_t accessed_nanos, int64_t modified_seconds,
                        int64_t modified_nanos, bool follow);
int ms_sys_fs_refine_error(int code, const char *path, size_t length);
int ms_sys_fs_symlink(const char *target, const char *path);
int ms_sys_fs_chmod_link(const char *path, uint32_t mode);

int ms_sys_fs_set_times_fd(int fd, int64_t accessed_seconds, int64_t accessed_nanos, int64_t modified_seconds,
                           int64_t modified_nanos);
int ms_sys_fs_try_lock(int fd, bool exclusive, bool *taken);
int ms_sys_fs_unlock(int fd);
bool ms_sys_fs_waitable(int fd);
int ms_sys_fs_read_ready(int fd);
int ms_sys_fs_clone_file(int output, int input);

bool ms_sys_fs_watch_recursive(void);
bool ms_sys_fs_watch_names_self(void);
bool ms_sys_fs_watch_drops_batches(void);
const char *ms_sys_fs_watch_ready_prefix(void);

int ms_sys_fs_redirect_null(int which);

#endif

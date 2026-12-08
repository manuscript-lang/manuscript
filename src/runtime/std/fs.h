/* runtime/std/fs.h: slim @std/fs, @std/io, and descriptor stream shims over libuv. */
#ifndef MS_RUNTIME_STD_FS_H
#define MS_RUNTIME_STD_FS_H

#include <uv.h>

#include "base/bytes.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/ostext.h"
#include "base/strbuild.h"
#include "base/string.h"

#define MS_FS_UNLIMITED INT64_MAX

typedef struct MsFsStatRaw {
  int64_t size, mode, block_size, blocks, rdev, device, inode, links, uid, gid;
  int64_t m_sec, m_ns, a_sec, a_ns, c_sec, c_ns, b_sec, b_ns, created_present;
} MsFsStatRaw;
_Static_assert(sizeof(MsFsStatRaw) == 152, "NativeStat layout");

typedef struct MsFsDirEntry {
  MsBytes name;
  int64_t kind;
} MsFsDirEntry;
_Static_assert(sizeof(MsFsDirEntry) == 32, "NativeDirEntry layout");

typedef struct MsFsTimestamp { int64_t seconds, nanos; } MsFsTimestamp;
typedef struct MsFsFilesystem { int64_t kind, block_size, blocks, blocks_free, blocks_available, files, files_free; } MsFsFilesystem;
typedef struct MsFsEvent { MsString path, kind; } MsFsEvent;

int ms_fs_stat_path(const char *path, bool follow, uv_stat_t *out);
int ms_fs_fstat(uv_file fd, uv_stat_t *out);
bool ms_fs_is_directory(const uv_stat_t *stat);
bool ms_fs_text_ok(MsSpan bytes);
void ms_fs_append_lossy(MsStrBuild *out, MsSpan bytes);
bool ms_fs_limit(uint8_t present, int64_t value, int64_t *out);

uint8_t msstd_fs_admit(int64_t bytes);
void msstd_fs_release(void);
uint8_t msstd_fs_stat_raw(const MsBytes *path, uint8_t follow, MsFsStatRaw *out, MsString *err);
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsString *err);
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsString *err);
uint8_t msstd_fs_scandir_typed(const MsBytes *path, MsList *out, MsString *err);
uint8_t msstd_fs_path_op(int64_t op, const MsBytes *path, const MsBytes *other, int64_t a, int64_t b, uint8_t follow, MsString *err);
uint8_t msstd_fs_read_link(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_canonicalize(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *accessed, const MsFsTimestamp *modified, uint8_t follow, MsString *err);
void msstd_fs_tmpdir(MsString *out);
int64_t msstd_fs_random_u32(void);
uint8_t msstd_fs_wait_tick(int64_t interval_ns, MsString *err);
uint8_t msstd_fs_read_file(const MsString *path, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, uint8_t replace, MsString *err);
uint8_t msstd_fs_append_file(const MsString *path, const MsBytes *data, MsString *err);

uint8_t msstd_fs_open(const MsBytes *path, int64_t mode_code, int64_t mode, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone(const MsObj *handle, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone_into(MsObj *output, MsObj *input, MsString *err);
uint8_t msstd_io_read(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_io_write_bytes(MsObj *handle, const MsBytes *data, MsString *err);
uint8_t msstd_io_close(MsObj *handle, MsString *err);
uint8_t msstd_fs_file_pread(MsObj *handle, int64_t offset, int64_t max_bytes, uint8_t positioned, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_pwrite(MsObj *handle, int64_t offset, const MsBytes *data, uint8_t positioned, MsString *err);
uint8_t msstd_fs_file_read_file(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_seek(MsObj *handle, int64_t offset, int64_t origin, int64_t *out, MsString *err);
uint8_t msstd_fs_file_stat_raw(MsObj *handle, MsFsStatRaw *out, MsString *err);
void msstd_fs_file_name(const MsObj *handle, MsString *out);
uint8_t msstd_fs_file_op(MsObj *handle, int64_t op, int64_t a, int64_t b, int64_t *out, MsString *err);
uint8_t msstd_fs_file_set_times(MsObj *handle, const MsFsTimestamp *accessed, const MsFsTimestamp *modified, MsString *err);

uint8_t msstd_io_redirect_null(int64_t which, MsString *err);
uint8_t msstd_io_stdout_status(uint8_t flush, MsString *err);

uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_events, int64_t events, const MsString *overflow, MsObj **out, MsString *err);
uint8_t msstd_fs_watch_next(MsObj *handle, MsList *out, MsString *err);
void msstd_fs_watch_close(MsObj *handle);

#endif

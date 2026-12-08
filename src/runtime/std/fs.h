/* runtime/std/fs.h: the path-based @std/fs natives (fs_*.c) on libuv. Fallible natives return a status (0 ok,
 * otherwise MS_STATUS_*) and always fill `err`: empty unless the status is MS_STATUS_FAILED, which carries the host's
 * text, or the path a status names. The file-system calls run on the blocking pool (io/pool.h). Results are written
 * only on success. */
#ifndef MS_RUNTIME_STD_FS_H
#define MS_RUNTIME_STD_FS_H

#include "abi/status.h"
#include "base/bytes.h"
#include "base/desc.h"
#include "base/map.h"
#include "base/string.h"

/* A Timestamp at the layout the compiler gives the native time type. */
typedef struct MsFsTimestamp {
  int64_t seconds;
  int64_t nanos;
} MsFsTimestamp;

/* A FileInfo at the layout the compiler gives the record, field by field in declaration order: `kind` is the
 * FileKind case index, `exact` the Map[String, BigInt] of unbounded copies, and `created` a nullable Timestamp (its
 * presence flag, padded, then the Timestamp). */
typedef struct MsFsInfo {
  MsString name;
  int64_t size;
  int64_t kind;
  MsFsTimestamp modified, accessed, changed;
  int64_t mode, permissions, block_size, blocks, rdev;
  MsMap exact;
  int64_t device, inode, links, uid, gid;
  uint64_t created_present;
  MsFsTimestamp created;
} MsFsInfo;

_Static_assert(sizeof(MsFsInfo) == 240, "FileInfo layout");




/* Filesystem status: type id, block size, blocks, free, available, files, free files. */
typedef struct MsFsFilesystem {
  int64_t kind, block_size, blocks, blocks_free, blocks_available, files, files_free;
} MsFsFilesystem;

/* One DirectoryEntry: the name, then two flag bytes. */
typedef struct MsFsEntry {
  MsString name;
  uint8_t directory;
  uint8_t symlink;
} MsFsEntry;

/* Takes an admission permit for copying `bytes` for a pool job, parking while the pool is full. True when one is held
 * and msstd_fs_release must follow. */
uint8_t msstd_fs_admit(int64_t bytes);
/* Returns a permit from msstd_fs_admit. */
void msstd_fs_release(void);

uint8_t msstd_fs_access(const MsString *path, int64_t mode, MsString *err);
uint8_t msstd_fs_append_file(const MsString *path, const MsBytes *data, MsString *err);
uint8_t msstd_fs_canonicalize(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_chmod(const MsBytes *path, int64_t mode, uint8_t follow, MsString *err);
uint8_t msstd_fs_chown(const MsString *path, int64_t uid, int64_t gid, uint8_t follow, MsString *err);
uint8_t msstd_fs_create_directory(const MsBytes *path, uint8_t recursive, MsString *err);
uint8_t msstd_fs_create_link(const MsBytes *path, const MsBytes *target, MsString *err);
/* 1 when the path names anything, 0 when it or a directory part is missing; other failures are errors. */
uint8_t msstd_fs_exists(const MsString *path, uint8_t follow, int64_t *out, MsString *err);
uint8_t msstd_fs_hard_link(const MsString *source, const MsString *destination, MsString *err);
/* Lists a directory sorted by name into a `List[DirectoryEntry]`. */
uint8_t msstd_fs_list(const MsString *path, uint8_t has_limit, int64_t limit, MsList *out, MsString *err);
/* Lists raw entry byte names in native order without pre-statting or UTF-8 lossy conversion. */
uint8_t msstd_fs_scandir(const MsBytes *path, MsList *out, MsString *err);
/* Reads a whole file as bytes. */
uint8_t msstd_fs_read_file(const MsString *path, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_read_link(const MsBytes *path, MsBytes *out, MsString *err);
uint8_t msstd_fs_remove(const MsBytes *path, uint8_t recursive, MsString *err);
uint8_t msstd_fs_rename(const MsString *source, const MsString *destination, MsString *err);
uint8_t msstd_fs_set_times(const MsBytes *path, const MsFsTimestamp *accessed, const MsFsTimestamp *modified,
                           uint8_t follow, MsString *err);
/* `follow` resolves a final symbolic link (stat), otherwise it reports the link (lstat). */
uint8_t msstd_fs_stat(const MsBytes *path, uint8_t follow, MsFsInfo *out, MsString *err);
uint8_t msstd_fs_stat_filesystem(const MsString *path, MsFsFilesystem *out, MsString *err);
uint8_t msstd_fs_temporary_directory(const MsString *pattern, MsString *out, MsString *err);
uint8_t msstd_fs_temporary_remove(const MsString *path, MsString *err);
void msstd_fs_temporary_root(MsString *out);
uint8_t msstd_fs_truncate(const MsString *path, int64_t size, MsString *err);
/* Writes bytes to a file (`replace` truncates, otherwise the file must not exist). */
uint8_t msstd_fs_write_file(const MsString *path, const MsBytes *data, uint8_t replace, MsString *err);

/* Directory cursors: handles the runtime drops. */
uint8_t msstd_fs_directory_open(const MsString *path, MsObj **out, MsString *err);
/* The next entry in native order; MS_STATUS_NONE at the end. */
uint8_t msstd_fs_directory_read(MsObj *handle, MsFsEntry *out, MsString *err);
void msstd_fs_directory_close(MsObj *handle);
void msstd_fs_directory_path(const MsObj *handle, MsString *out);

/* File handles: a handle is the host stream (stream.h) over an opened file. */
uint8_t msstd_fs_open(const MsBytes *path, const MsString *mode_text, int64_t mode, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone(const MsObj *handle, MsObj **out, MsString *err);
uint8_t msstd_fs_file_clone_into(MsObj *output, MsObj *input, MsString *err);
uint8_t msstd_fs_file_read_at(MsObj *handle, int64_t offset, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_read_file(MsObj *handle, uint8_t has_max, int64_t max, MsBytes *out, MsString *err);
uint8_t msstd_fs_file_write_at(MsObj *handle, int64_t offset, const MsBytes *data, MsString *err);
uint8_t msstd_fs_file_read_vectors(MsObj *handle, const MsList *sizes, int64_t offset, MsList *out, MsString *err);
uint8_t msstd_fs_file_write_vectors(MsObj *handle, const MsList *buffers, int64_t offset, MsString *err);
uint8_t msstd_fs_file_seek(MsObj *handle, int64_t offset, int64_t origin, int64_t *out, MsString *err);
uint8_t msstd_fs_file_stat(MsObj *handle, MsFsInfo *out, MsString *err);
uint8_t msstd_fs_file_truncate(MsObj *handle, int64_t size, MsString *err);
uint8_t msstd_fs_file_sync(MsObj *handle, MsString *err);
uint8_t msstd_fs_file_data_sync(MsObj *handle, MsString *err);
/* Tries an advisory lock on the whole file; 0 in `*out` when another handle holds a conflicting one. */
uint8_t msstd_fs_file_try_lock(MsObj *handle, uint8_t exclusive, int64_t *out, MsString *err);
uint8_t msstd_fs_file_unlock(MsObj *handle, MsString *err);
uint8_t msstd_fs_file_chmod(MsObj *handle, int64_t mode, MsString *err);
uint8_t msstd_fs_file_chown(MsObj *handle, int64_t uid, int64_t gid, MsString *err);
uint8_t msstd_fs_file_set_times(MsObj *handle, const MsFsTimestamp *accessed, const MsFsTimestamp *modified,
                               MsString *err);

/* One watcher event: the path, and `rename` (an entry appeared or went) or `change`. */
typedef struct MsFsEvent {
  MsString path;
  MsString kind;
} MsFsEvent;

uint8_t msstd_fs_watch(const MsString *path, uint8_t recursive, int64_t interval_ns, uint8_t has_max, int64_t max,
                       MsObj **out, MsString *err);
uint8_t msstd_fs_watch_native(const MsString *path, uint8_t recursive, uint8_t has_max, int64_t max, uint8_t has_events,
                              int64_t events, const MsString *overflow, MsObj **out, MsString *err);
/* The next batch of events (a list of MsFsEvent), parking until there is one; MS_STATUS_NONE once a watched root is gone. */
uint8_t msstd_fs_watch_next(MsObj *handle, MsList *out, MsString *err);
void msstd_fs_watch_close(MsObj *handle);

#endif

/* The whole-file and directory operations of base/file.h, on libuv's synchronous file-system calls so every host takes
 * the same code. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */
#define _DARWIN_C_SOURCE /* flock on macOS under -std=c17 */

#include "base/file.h"
#include "base/strbuild.h"
#include <errno.h>
#include <string.h>
#include <uv.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/file.h>
#endif
#include "base/ostext.h"
#include "base/fatal.h"

#include "base/alloc.h"
#include "base/cstr.h"
#include "base/dir.h"
#include "base/path.h"

enum { READ_CHUNK = 16384, FILE_MODE = 0666, DIRECTORY_MODE = 0777, MS_PATH_BUFFER = 4096 };

/* Runs one synchronous call and cleans its request up; the result is the libuv status (negative on failure). */
#define FS_CALL(call, name, ...)                                                    \
  do {                                                                              \
    MsStackCStr text_;                                                              \
    uv_fs_t request_;                                                               \
    result_ = call(NULL, &request_, ms_stack_cstr_init(&text_, name), __VA_ARGS__); \
    uv_fs_req_cleanup(&request_);                                                   \
    ms_stack_cstr_free(&text_);                                                     \
  } while (0)

static int open_file(MsSpan path, int flags, int mode) {
  MsStackCStr name;
  uv_fs_t request;
  const int fd = uv_fs_open(NULL, &request, ms_stack_cstr_init(&name, path), flags, mode, NULL);
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  return fd;
}

int ms_file_close_fd(int fd) {
  uv_fs_t request;
  const int code = uv_fs_close(NULL, &request, fd, NULL);
  uv_fs_req_cleanup(&request);
  return code;
}

bool ms_file_read(MsSpan path, MsBytes *out) {
  const int fd = open_file(path, UV_FS_O_RDONLY, 0);
  if (fd < 0) return false;
  MsBytes bytes = {0};
  int count = 0;
  do {
    uint8_t *room = ms_list_extend(&bytes, 1, READ_CHUNK);
    uv_buf_t buffer = uv_buf_init((char *)room, READ_CHUNK);
    uv_fs_t request;
    count = (int)uv_fs_read(NULL, &request, fd, &buffer, 1, -1, NULL);
    uv_fs_req_cleanup(&request);
    bytes.len -= READ_CHUNK - (count > 0 ? (size_t)count : 0);
  } while (count > 0);
  (void)ms_file_close_fd(fd);
  if (count < 0) {
    ms_bytes_free(&bytes);
    return false;
  }
  ms_bytes_free(out);
  *out = bytes;
  return true;
}

bool ms_file_write(MsSpan path, MsSpan data) {
  const int fd = open_file(path, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_TRUNC, FILE_MODE);
  if (fd < 0) return false;
  size_t written = 0;
  bool ok = true;
  while (ok && written < data.len) {
    const size_t remaining = data.len - written;
    const unsigned int chunk = remaining > (size_t)INT32_MAX ? (unsigned int)INT32_MAX : (unsigned int)remaining;
    uv_buf_t buffer = uv_buf_init((char *)(uintptr_t)(data.ptr + written), chunk);
    uv_fs_t request;
    const int count = (int)uv_fs_write(NULL, &request, fd, &buffer, 1, -1, NULL);
    uv_fs_req_cleanup(&request);
    ok = count > 0;
    written += ok ? (size_t)count : 0;
  }
  (void)ms_file_close_fd(fd);
  return ok;
}

/* The mode of `path`, following links; false when it does not exist. */
static bool stat_mode(MsSpan path, uint64_t *mode) {
  MsStackCStr name;
  uv_fs_t request;
  const bool ok = uv_fs_stat(NULL, &request, ms_stack_cstr_init(&name, path), NULL) == 0;
  *mode = ok ? request.statbuf.st_mode : 0;
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  return ok;
}

bool ms_file_is_regular(MsSpan path) {
  uint64_t mode = 0;
  return stat_mode(path, &mode) && (mode & S_IFMT) == S_IFREG;
}

bool ms_dir_exists(MsSpan path) {
  uint64_t mode = 0;
  return stat_mode(path, &mode) && (mode & S_IFMT) == S_IFDIR;
}

static bool make_one(MsSpan path) {
  int result_ = 0;
  FS_CALL(uv_fs_mkdir, path, DIRECTORY_MODE, NULL);
  return result_ == 0 || result_ == UV_EEXIST;
}

static bool is_dir_sep(uint8_t c) {
#ifdef _WIN32
  return c == '/' || c == '\\';
#else
  return c == '/';
#endif
}

bool ms_dir_make_all(MsSpan path) {
  for (size_t end = 1; end <= path.len; end++) {
    if (end != path.len && !is_dir_sep(path.ptr[end])) continue;
    if (is_dir_sep(path.ptr[end - 1])) continue;
    const bool drive = end == 2 && path.ptr[1] == ':'; /* "C:" names a drive, not a directory */
    if (!drive && !make_one(ms_span_of(path.ptr, end))) return false;
  }
  return true;
}

bool ms_dir_make_temp(MsSpan parent, MsSpan prefix, MsString *path) {
  MsStrBuild pattern = ms_strbuild_new();
  ms_strbuild_append(&pattern, parent);
  ms_strbuild_append_byte(&pattern, '/');
  ms_strbuild_append(&pattern, prefix);
  ms_strbuild_append_text(&pattern, "XXXXXX");
  MsStackCStr name;
  uv_fs_t request;
  const bool ok = uv_fs_mkdtemp(NULL, &request, ms_stack_cstr_init(&name, ms_strbuild_span(&pattern)), NULL) == 0;
  if (ok) {
    ms_string_release(path);
    *path = ms_string_from_span(ms_span_of_text(request.path));
  }
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  ms_strbuild_free(&pattern);
  return ok;
}

bool ms_file_rename(MsSpan from, MsSpan to) {
  MsStackCStr source, target;
  uv_fs_t request;
  const bool ok =
      uv_fs_rename(NULL, &request, ms_stack_cstr_init(&source, from), ms_stack_cstr_init(&target, to), NULL) == 0;
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&source);
  ms_stack_cstr_free(&target);
  return ok;
}

bool ms_file_hard_link(MsSpan from, MsSpan to) {
  MsStackCStr source, target;
  uv_fs_t request;
  const bool ok =
      uv_fs_link(NULL, &request, ms_stack_cstr_init(&source, from), ms_stack_cstr_init(&target, to), NULL) == 0;
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&source);
  ms_stack_cstr_free(&target);
  return ok;
}

void ms_path_remove(MsSpan path) {
  int result_ = 0;
  FS_CALL(uv_fs_unlink, path, NULL);
  if (result_ != 0) FS_CALL(uv_fs_rmdir, path, NULL);
  (void)result_;
}

void ms_path_remove_tree(MsSpan path) {
  MsDirEntryList entries = {0};
  if (ms_dir_list(path, &entries)) {
    for (size_t index = 0; index < entries.len; index++) {
      MsStrBuild child = ms_strbuild_new();
      ms_strbuild_append(&child, path);
      ms_strbuild_append_byte(&child, '/');
      ms_strbuild_append(&child, ms_string_span(&entries.ptr[index].name));
      if (entries.ptr[index].kind == MS_PATH_DIRECTORY)
        ms_path_remove_tree(ms_strbuild_span(&child));
      else
        ms_path_remove(ms_strbuild_span(&child));
      ms_strbuild_free(&child);
    }
  }
  ms_dir_entries_free(&entries);
  ms_path_remove(path);
}

/* The errno a libuv status stands for. libuv returns the status from realpath and sets errno only where it calls
 * the C library, which the Windows implementation does not, so a caller reading errno would see a stale value. */
static int errno_of_status(int status) {
  switch (status) {
    case UV_ENOENT: return ENOENT;
    case UV_ENOTDIR: return ENOTDIR;
    case UV_EACCES: return EACCES;
    case UV_ELOOP: return ELOOP;
    case UV_ENAMETOOLONG: return ENAMETOOLONG;
    default: return EIO;
  }
}

bool ms_file_real_path(MsSpan path, MsString *out) {
  MsStackCStr name;
  uv_fs_t request;
  const int status = uv_fs_realpath(NULL, &request, ms_stack_cstr_init(&name, path), NULL);
  const bool ok = status == 0;
  if (ok) {
    const MsSpan real = ms_span_of_text(request.ptr);
    ms_path_from_os(request.ptr, real.len);
    ms_string_release(out);
    *out = ms_string_from_span(real);
  }
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  if (!ok) errno = errno_of_status(status);
  return ok;
}

bool ms_dir_current(MsString *path) {
  char buffer[MS_PATH_BUFFER];
  size_t size = sizeof buffer;
  int code = uv_cwd(buffer, &size);
  if (code == 0) {
    ms_path_from_os(buffer, size);
    ms_string_release(path);
    *path = ms_string_from_span(ms_span_of((const uint8_t *)buffer, size));
    return true;
  }
  if (code != UV_ENOBUFS) return false;
  char *grown = ms_alloc(size);
  code = uv_cwd(grown, &size);
  if (code == 0) {
    ms_path_from_os(grown, size);
    ms_string_release(path);
    *path = ms_string_from_span(ms_span_of((const uint8_t *)grown, size));
  }
  ms_free(grown);
  return code == 0;
}

MsString ms_temp_dir(void) {
  char buffer[MS_PATH_BUFFER];
  size_t size = sizeof buffer;
  int code = uv_os_tmpdir(buffer, &size);
  if (code == 0) {
    ms_path_from_os(buffer, size);
    return ms_string_from_span(ms_span_of((const uint8_t *)buffer, size));
  }
  if (code != UV_ENOBUFS) return ms_string_from_span(ms_span_of_text("/tmp"));
  char *grown = ms_alloc(size);
  code = uv_os_tmpdir(grown, &size);
  MsString result = ms_string_empty();
  if (code == 0) {
    ms_path_from_os(grown, size);
    result = ms_string_from_span(ms_span_of((const uint8_t *)grown, size));
  } else {
    result = ms_string_from_span(ms_span_of_text("/tmp"));
  }
  ms_free(grown);
  return result;
}

/* ---- Merged from src/base/dir.c ---- */
/* The directory listing and path classification of base/dir.h, on libuv. */

static MsPathKind kind_of_mode(uint64_t mode) {
  switch (mode & S_IFMT) {
    case S_IFREG: return MS_PATH_FILE;
    case S_IFDIR: return MS_PATH_DIRECTORY;
    case S_IFLNK: return MS_PATH_SYMLINK;
    default: return MS_PATH_OTHER;
  }
}

MsPathKind ms_path_kind(MsSpan path) {
  MsStackCStr name;
  uv_fs_t request;
  const bool ok = uv_fs_lstat(NULL, &request, ms_stack_cstr_init(&name, path), NULL) == 0;
  const MsPathKind kind = ok ? kind_of_mode(request.statbuf.st_mode) : MS_PATH_MISSING;
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  return kind;
}

static MsPathKind kind_of_entry(MsSpan directory, const uv_dirent_t *entry) {
  switch (entry->type) {
    case UV_DIRENT_FILE: return MS_PATH_FILE;
    case UV_DIRENT_DIR: return MS_PATH_DIRECTORY;
    case UV_DIRENT_LINK: return MS_PATH_SYMLINK;
    case UV_DIRENT_UNKNOWN: {
      /* The file system did not say: ask it. */
      MsStrBuild full = ms_strbuild_new();
      ms_strbuild_append(&full, directory);
      ms_strbuild_append_byte(&full, '/');
      ms_strbuild_append_text(&full, entry->name);
      const MsPathKind kind = ms_path_kind(ms_strbuild_span(&full));
      ms_strbuild_free(&full);
      return kind;
    }
    default: return MS_PATH_OTHER;
  }
}

bool ms_dir_list(MsSpan path, MsDirEntryList *out) {
  MsStackCStr name;
  uv_fs_t request;
  const int count = uv_fs_scandir(NULL, &request, ms_stack_cstr_init(&name, path), 0, NULL);
  ms_stack_cstr_free(&name);
  if (count < 0) {
    uv_fs_req_cleanup(&request);
    return false;
  }
  uv_dirent_t entry;
  while (uv_fs_scandir_next(&request, &entry) == 0) { /* "." and ".." are never listed */
    ms_dir_entry_list_push(out, (MsDirEntry){.name = ms_string_from_span(ms_span_of_text(entry.name)),
                                             .kind = kind_of_entry(path, &entry)});
  }
  uv_fs_req_cleanup(&request);
  return true;
}

void ms_dir_entries_free(MsDirEntryList *entries) {
  for (size_t i = 0; i < entries->len; i++) ms_string_release(&entries->ptr[i].name);
  ms_dir_entry_list_free(entries);
}

/* ---- Merged from src/base/file_lock.c ---- */
/* The advisory file lock of base/file.h: flock on POSIX hosts, LockFileEx on Windows. The kernel drops the lock when the
 * descriptor closes, including when the process dies, so no lock outlives its holder. */

enum { LOCK_FILE_MODE = 0666 };

/* True when the lock was taken; false when another holder has it or the call failed. */
static bool lock_descriptor(int fd, bool exclusive) {
#ifdef _WIN32
  const HANDLE handle = (HANDLE)uv_get_osfhandle(fd);
  if (handle == INVALID_HANDLE_VALUE) return false;
  OVERLAPPED range = {0};
  const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
  return LockFileEx(handle, flags, 0, MAXDWORD, MAXDWORD, &range) != 0;
#else
  int result = -1;
  do {
    result = flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB);
  } while (result != 0 && errno == EINTR);
  return result == 0;
#endif
}

bool ms_file_try_lock(MsSpan path, bool exclusive, int *fd) {
  MsStackCStr name;
  uv_fs_t request;
  const int opened =
      uv_fs_open(NULL, &request, ms_stack_cstr_init(&name, path), UV_FS_O_RDWR | UV_FS_O_CREAT, LOCK_FILE_MODE, NULL);
  uv_fs_req_cleanup(&request);
  ms_stack_cstr_free(&name);
  if (opened < 0) return false;
  if (!lock_descriptor(opened, exclusive)) {
    (void)ms_file_close_fd(opened);
    return false;
  }
  *fd = opened;
  return true;
}

/* ---- Merged from src/base/ostext.c ---- */
/* Owns the NUL-terminated copies and error messages that OS calls need (see ostext.h). */

MsOsText ms_os_text_new(MsSpan span) {
  size_t size = 0;
  if (!ms_size_add(span.len, 1, &size)) ms_fatal(MS_FATAL_OVERFLOW, "os text size");
  uint8_t *bytes = ms_alloc(size);
  if (span.len != 0) __builtin_memcpy(bytes, span.ptr, span.len);
  bytes[span.len] = 0;
  return (MsOsText){.ptr = (char *)bytes};
}

void ms_os_text_free(MsOsText *text) {
  ms_free(text->ptr);
  text->ptr = NULL;
}

void ms_os_error_text(int error_number, MsStrBuild *out) {
  char message[128] = "unknown error";
#ifdef _WIN32
  if (strerror_s(message, sizeof message, error_number) != 0) {
    ms_strbuild_append_text(out, "error ");
    ms_strbuild_append_i64(out, error_number);
    return;
  }
#else
  if (strerror_r(error_number, message, sizeof message) != 0) {
    ms_strbuild_append_text(out, "error ");
    ms_strbuild_append_i64(out, error_number);
    return;
  }
#endif
  ms_strbuild_append_text(out, message);
}

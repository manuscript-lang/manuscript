/* Windows OS services using <uv.h>/<windows.h>: stack-overflow VEH, pipe/fd probes, and filesystem helpers. */
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>
#include <windows.h>

#include "base/ostext.h"
#include "base/strbuild.h"
#include "runtime/sys/fs.h"
#include "runtime/sys/sys.h"

/* ---- stack-overflow vectored exception handler ---- */

#define STACK_OVERFLOW_CODE ((DWORD)0xC00000FDu)
#define ACCESS_VIOLATION_CODE ((DWORD)0xC0000005u)

static _Atomic(MsSysFaultFn) fault_callback;
static atomic_flag veh_installed = ATOMIC_FLAG_INIT;

static LONG WINAPI on_exception(EXCEPTION_POINTERS *pointers) {
  const EXCEPTION_RECORD *const record = pointers->ExceptionRecord;
  MsSysFaultFn const cb = atomic_load_explicit(&fault_callback, memory_order_acquire);
  if (cb == NULL) return EXCEPTION_CONTINUE_SEARCH;
  if (record->ExceptionCode == STACK_OVERFLOW_CODE) {
#if defined(__x86_64__)
    cb((uintptr_t)pointers->ContextRecord->Rsp);
#else
    cb((uintptr_t)pointers->ContextRecord->Sp);
#endif
  } else if (record->ExceptionCode == ACCESS_VIOLATION_CODE && record->NumberParameters >= 2) {
    cb((uintptr_t)record->ExceptionInformation[1]);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

bool ms_sys_fault_handler_install(MsSysFaultFn callback) {
  atomic_store_explicit(&fault_callback, callback, memory_order_release);
  if (atomic_flag_test_and_set(&veh_installed)) return true;
  return AddVectoredExceptionHandler(1, on_exception) != NULL;
}

/* ---- descriptor and pipe readiness ---- */

bool ms_sys_fd_get_nonblocking(int fd, bool *on) {
  (void)fd;
  (void)on;
  return false;
}
bool ms_sys_fd_set_nonblocking(int fd, bool on) {
  (void)fd;
  (void)on;
  return false;
}
bool ms_sys_fd_wait_readable(int fd, int64_t timeout_ns) {
  (void)fd;
  (void)timeout_ns;
  return false;
}
bool ms_sys_fd_ready(int fd, bool writes, bool *ready) {
  (void)fd;
  (void)writes;
  *ready = true;
  return false;
}
bool ms_sys_fd_wait_any(MsSysFdWait *entries, size_t count) {
  (void)entries;
  (void)count;
  return false;
}
bool ms_sys_wake_open(int fds[2]) {
  (void)fds;
  return false;
}
void ms_sys_wake_send(int write_fd) { (void)write_fd; }
void ms_sys_wake_drain(int read_fd) { (void)read_fd; }
void ms_sys_wake_close(const int fds[2]) { (void)fds; }

/* Returns -1 if not a pipe, 1 if pipe has data or is broken/EOF, 0 if an empty pipe that would block. */
int ms_sys_fs_read_ready(int fd) {
  const HANDLE handle = (HANDLE)uv_get_osfhandle(fd);
  if (handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_PIPE) return -1;
  DWORD available = 0;
  if (!PeekNamedPipe(handle, NULL, 0, NULL, &available, NULL)) return 1;
  return available > 0 ? 1 : 0;
}

bool ms_sys_fd_readable_now(int fd) { return ms_sys_fs_read_ready(fd) != 0; }

/* ---- filesystem helpers ---- */

static double seconds_of(int64_t seconds, int64_t nanos) { return (double)seconds + (double)nanos / 1e9; }

int ms_sys_fs_set_times(const char *path, int64_t as, int64_t an, int64_t ms, int64_t mn, bool follow) {
  uv_fs_t request;
  const double a = seconds_of(as, an), m = seconds_of(ms, mn);
  const int code =
      follow ? uv_fs_utime(NULL, &request, path, a, m, NULL) : uv_fs_lutime(NULL, &request, path, a, m, NULL);
  uv_fs_req_cleanup(&request);
  return code;
}

int ms_sys_fs_chmod_link(const char *path, uint32_t mode) {
  (void)path;
  (void)mode;
  return UV_ENOTSUP;
}

int ms_sys_fs_set_times_fd(int fd, int64_t as, int64_t an, int64_t ms, int64_t mn) {
  uv_fs_t request;
  const int code = uv_fs_futime(NULL, &request, fd, seconds_of(as, an), seconds_of(ms, mn), NULL);
  uv_fs_req_cleanup(&request);
  return code;
}

int ms_sys_fs_try_lock(int fd, bool exclusive, bool *taken) {
  const HANDLE handle = (HANDLE)uv_get_osfhandle(fd);
  if (handle == INVALID_HANDLE_VALUE) return UV_EBADF;
  OVERLAPPED range = {0};
  if (LockFileEx(handle, LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, MAXDWORD, MAXDWORD,
                 &range)) {
    *taken = true;
    return 0;
  }
  const DWORD err = GetLastError();
  if (err == ERROR_LOCK_VIOLATION) {
    *taken = false;
    return 0;
  }
  return uv_translate_sys_error((int)err);
}

int ms_sys_fs_unlock(int fd) {
  const HANDLE handle = (HANDLE)uv_get_osfhandle(fd);
  if (handle == INVALID_HANDLE_VALUE) return UV_EBADF;
  OVERLAPPED range = {0};
  return UnlockFileEx(handle, 0, MAXDWORD, MAXDWORD, &range) ? 0 : uv_translate_sys_error((int)GetLastError());
}

bool ms_sys_fs_waitable(int fd) {
  (void)fd;
  return false;
}
int ms_sys_fs_clone_file(int output, int input) {
  (void)output;
  (void)input;
  return UV_ENOTSUP;
}
bool ms_sys_fs_watch_recursive(void) { return true; }
bool ms_sys_fs_watch_names_self(void) { return false; }
bool ms_sys_fs_watch_drops_batches(void) { return true; }
const char *ms_sys_fs_watch_ready_prefix(void) { return ""; }

static int crt_error(int err) {
  switch (err) {
    case EACCES: return UV_EACCES;
    case EBADF: return UV_EBADF;
    case EMFILE: return UV_EMFILE;
    case ENOENT: return UV_ENOENT;
    case EINVAL: return UV_EINVAL;
    case ENOMEM: return UV_ENOMEM;
    default: return UV_EIO;
  }
}

int ms_sys_fs_redirect_null(int which) {
  const int null = _open("NUL", _O_RDWR);
  if (null < 0) return crt_error(errno);
  if (null == which) return 0;
  const int code = _dup2(null, which) < 0 ? crt_error(errno) : 0;
  (void)_close(null);
  return code;
}

enum { COMPONENT_LIMIT = 255 };

int ms_sys_fs_refine_error(int code, const char *path, size_t length) {
  if (code != UV_ENOENT) return code;
  size_t units = 0;
  for (size_t at = 0; at < length; at++) {
    const unsigned char byte = (unsigned char)path[at];
    if (byte == '/' || byte == '\\')
      units = 0;
    else if ((byte & 0xC0) != 0x80)
      units += byte >= 0xF0 ? 2 : 1;
    if (units > COMPONENT_LIMIT) return UV_ENAMETOOLONG;
  }
  return code;
}

static bool names_directory(const char *target, const char *path) {
  const bool rooted = target[0] == '/' || target[0] == '\\' || (target[0] != '\0' && target[1] == ':');
  const char *sep = NULL;
  for (const char *at = path; *at != '\0'; at++)
    if (*at == '/' || *at == '\\') sep = at;
  MsStrBuild joined = ms_strbuild_new();
  MsOsText text = {0};
  const char *resolved = target;
  if (!rooted && sep != NULL) {
    ms_strbuild_append(&joined, ms_span_of((const uint8_t *)path, (size_t)(sep - path) + 1));
    ms_strbuild_append_text(&joined, target);
    text = ms_os_text_new(ms_strbuild_span(&joined));
    resolved = text.ptr;
  }
  uv_fs_t request;
  const bool dir = uv_fs_stat(NULL, &request, resolved, NULL) == 0 && (request.statbuf.st_mode & 0170000u) == 0040000u;
  uv_fs_req_cleanup(&request);
  if (resolved != target) ms_os_text_free(&text);
  ms_strbuild_free(&joined);
  return dir;
}

int ms_sys_fs_symlink(const char *target, const char *path) {
  uv_fs_t request;
  const int code =
      uv_fs_symlink(NULL, &request, target, path, names_directory(target, path) ? UV_FS_SYMLINK_DIR : 0, NULL);
  uv_fs_req_cleanup(&request);
  return code;
}

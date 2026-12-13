/* The advisory file lock of base/file.h: flock on POSIX hosts, LockFileEx on Windows. The kernel drops the lock when the
 * descriptor closes, including when the process dies, so no lock outlives its holder. */
#define _POSIX_C_SOURCE 200809L /* libuv's headers need the POSIX types under -std=c17 */
#define _DARWIN_C_SOURCE /* flock on macOS under -std=c17 */

#include <errno.h>
#include <uv.h>

#include "base/cstr.h"
#include "base/file.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/file.h>
#endif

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

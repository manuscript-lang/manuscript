/* Standard output and error on Windows: binary mode, so bytes reach the file or console unchanged
   (text mode would turn every \n into \r\n). */
#include "runtime/sys/sys.h"

// NOLINTBEGIN(readability-identifier-naming): the names are the C runtime's
extern int _setmode(int fd, int mode);
// NOLINTEND(readability-identifier-naming)

enum { STDOUT_FD = 1, STDERR_FD = 2, MODE_BINARY = 0x8000 };

void ms_sys_stdout_prepare(void) {
  (void)_setmode(STDOUT_FD, MODE_BINARY);
  (void)_setmode(STDERR_FD, MODE_BINARY);
}

// NOLINTBEGIN(readability-identifier-naming): the names are the C runtime's
extern int _write(int fd, const void *buffer, unsigned count);
// NOLINTEND(readability-identifier-naming)

enum { WRITE_FAILED = 5 /* EIO */, WRITE_CHUNK = 1 << 30 };

/* The same descriptor the C library's stdout wrote to, so a redirect of descriptor 1 is followed. */
int ms_sys_stdout_write(MsSpan bytes) {
  size_t done = 0;
  while (done < bytes.len) {
    const size_t left = bytes.len - done;
    const int count = _write(STDOUT_FD, bytes.ptr + done, (unsigned)(left < WRITE_CHUNK ? left : WRITE_CHUNK));
    if (count <= 0) {
      return WRITE_FAILED;
    }
    done += (size_t)count;
  }
  return 0;
}

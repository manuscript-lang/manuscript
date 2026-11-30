/* Standard output on Linux and macOS: descriptor 1, written by the runtime's own buffer (runtime/io/stdout.c). */
#include <errno.h>

#include "runtime/sys/sys.h"

extern long write(int fd, const void *buffer, unsigned long count);

enum { STDOUT_FD = 1 };

void ms_sys_stdout_prepare(void) {}

int ms_sys_stdout_write(MsSpan bytes) {
  size_t done = 0;
  while (done < bytes.len) {
    const long count = write(STDOUT_FD, bytes.ptr + done, bytes.len - done);
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count <= 0) {
      return count < 0 ? errno : EIO;
    }
    done += (size_t)count;
  }
  return 0;
}

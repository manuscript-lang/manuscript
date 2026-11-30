/* Standard streams on Linux and macOS: a closed descriptor 0, 1 or 2 is reopened on the null device. */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

#include "runtime/sys/sys.h"

void ms_sys_standard_streams_open(void) {
  for (int fd = 0; fd <= 2; fd++) {
    if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) {
      continue;
    }
    /* Every lower descriptor is open now and no other thread runs yet, so the lowest free number is `fd`. */
    const int null = open("/dev/null", O_RDWR);
    if (null >= 0 && null != fd) {
      (void)close(null);
    }
  }
}

/* Unit test of ms_sys_standard_streams_open: a program started with standard input, output or error closed still has
 * them open on the null device, so a descriptor the runtime opens later never takes number 0, 1 or 2. Windows has no
 * descriptor numbers to collide, so there is nothing to check. */
#include <stdio.h>

#include "runtime/sys/sys.h"

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
static int report; /* a copy of the original standard error, which the test closes */

static void fail(int line, const char *condition) {
  char text[256];
  const int length = snprintf(text, sizeof text, "standard_fds_unit.c:%d: %s\n", line, condition);
  if (length > 0) {
    (void)write(report, text, (size_t)length);
  }
  failures++;
}

#define CHECK(condition)                                                                                     \
  do {                                                                                                       \
    if (!(condition)) {                                                                                      \
      fail(__LINE__, #condition);                                                                            \
    }                                                                                                        \
  } while (0)

static void check_null_device(int fd) {
  struct stat info;
  CHECK(fstat(fd, &info) == 0);
  CHECK(S_ISCHR(info.st_mode));
}

int main(void) {
  report = fcntl(2, F_DUPFD, 10);
  if (report < 0) {
    return 2;
  }
  (void)close(0);
  (void)close(1);
  (void)close(2);

  ms_sys_standard_streams_open();

  for (int fd = 0; fd <= 2; fd++) {
    check_null_device(fd);
  }
  char byte;
  CHECK(read(0, &byte, 1) == 0); /* end of input, not a block on some other descriptor */
  CHECK(write(1, "x", 1) == 1);
  CHECK(write(2, "x", 1) == 1);
  int pipe_fds[2];
  CHECK(pipe(pipe_fds) == 0);
  CHECK(pipe_fds[0] > 2 && pipe_fds[1] > 2);

  /* Open descriptors are left alone: closing and reopening is not done for a stream that is already there. */
  const int moved = dup(1);
  ms_sys_standard_streams_open();
  CHECK(moved > 2);
  CHECK(write(1, "x", 1) == 1);

  return failures == 0 ? 0 : 1;
}
#else
int main(void) { return 0; }
#endif

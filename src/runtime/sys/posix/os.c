/* POSIX OS layer (Linux & macOS): memory reservations, descriptors, faults, fs ops, reporting, and stdout. */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#ifdef __APPLE__
#include <sys/select.h>
#endif
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "runtime/sys/fs.h"
#include "runtime/sys/sys.h"

/* ---- memory reservations ---- */

void *ms_sys_map_anon(size_t len) {
  void *const memory = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  return memory == MAP_FAILED ? NULL : memory;
}

void ms_sys_unmap(void *p, size_t len) { munmap(p, len); }

void *ms_sys_map_region(size_t len) {
  size_t doubled = 0;
  if (!ms_size_mul(len, 2, &doubled)) return NULL;
  uint8_t *const raw = ms_sys_map_anon(doubled);
  if (raw == NULL) return NULL;
  const size_t mis = (uintptr_t)raw % len, head = mis == 0 ? 0 : len - mis, tail = len - head;
  uint8_t *const region = raw + head;
  if (head > 0) munmap(raw, head);
  if (tail > 0) munmap(region + len, tail);
#ifdef MADV_NOHUGEPAGE
  madvise(region, len, MADV_NOHUGEPAGE);
#endif
  return region;
}

bool ms_sys_commit(void *p, size_t len) {
  (void)p;
  (void)len;
  return true;
}  // NOLINT(readability-non-const-parameter)
bool ms_sys_commit_guard(void *p) {
  (void)p;
  return true;
}  // NOLINT(readability-non-const-parameter)

void ms_sys_release(void *p, size_t len) {
#ifdef __APPLE__
  madvise(p, len, MADV_FREE); /* macOS leaves MADV_DONTNEED a no-op */
#else
  madvise(p, len, MADV_DONTNEED);
#endif
}

bool ms_sys_guard(void *p, size_t len) {
#ifdef __linux__
#ifndef MADV_GUARD_INSTALL
#define MADV_GUARD_INSTALL 102
#endif
  if (madvise(p, len, MADV_GUARD_INSTALL) == 0) return true;
#endif
  return mprotect(p, len, PROT_NONE) == 0;
}

void ms_sys_yield(void) { (void)sched_yield(); }

/* ---- descriptors & wake pipes ---- */

_Static_assert(sizeof(MsSysFdWait) == sizeof(struct pollfd), "a wait entry matches struct pollfd");

bool ms_sys_fd_get_nonblocking(int fd, bool *on) {
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return false;
  *on = (flags & O_NONBLOCK) != 0;
  return true;
}

bool ms_sys_fd_set_nonblocking(int fd, bool on) {
  const int flags = fcntl(fd, F_GETFL);
  if (flags < 0) return false;
  const int wanted = on ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
  return wanted == flags || fcntl(fd, F_SETFL, wanted) == 0;
}

bool ms_sys_fd_ready(int fd, bool writes, bool *ready) {
#ifdef __APPLE__
  /* XNU poll() goes through kqueue and misses last-writer EOF on FIFOs; select() uses fifo_select() and sees it. */
  if (fd >= 0 && fd < FD_SETSIZE) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(fd, &set);
    struct timeval zero = {0, 0};
    int n = 0;
    do {
      n = select(fd + 1, writes ? NULL : &set, writes ? &set : NULL, NULL, &zero);
    } while (n < 0 && errno == EINTR);
    if (n < 0) return false;
    *ready = n > 0;
    return true;
  }
#endif
  struct pollfd entry = {.fd = fd, .events = writes ? POLLOUT : POLLIN, .revents = 0};
  if (poll(&entry, 1, 0) < 0 || (entry.revents & POLLNVAL) != 0) return false;
  *ready = entry.revents != 0;
  return true;
}

bool ms_sys_fd_wait_any(MsSysFdWait *entries, size_t count) {
  for (size_t i = 0; i < count; i++) entries[i].got = 0;
#ifdef __APPLE__
  bool can_select = true;
  int max_fd = -1;
  for (size_t i = 0; i < count; i++) {
    if (entries[i].fd < 0 || entries[i].fd >= FD_SETSIZE) {
      can_select = false;
      break;
    }
    if (entries[i].fd > max_fd) max_fd = entries[i].fd;
  }
  if (can_select && max_fd >= 0) {
    fd_set rfds;
    fd_set wfds;
    FD_ZERO(&rfds);
    FD_ZERO(&wfds);
    for (size_t i = 0; i < count; i++) {
      if ((entries[i].wants & MS_SYS_WAIT_READ) != 0) FD_SET(entries[i].fd, &rfds);
      if ((entries[i].wants & MS_SYS_WAIT_WRITE) != 0) FD_SET(entries[i].fd, &wfds);
    }
    const int n = select(max_fd + 1, &rfds, &wfds, NULL, NULL);
    if (n > 0) {
      for (size_t i = 0; i < count; i++) {
        if ((entries[i].wants & MS_SYS_WAIT_READ) != 0 && FD_ISSET(entries[i].fd, &rfds))
          entries[i].got = (int16_t)(entries[i].got | MS_SYS_WAIT_READ);
        if ((entries[i].wants & MS_SYS_WAIT_WRITE) != 0 && FD_ISSET(entries[i].fd, &wfds))
          entries[i].got = (int16_t)(entries[i].got | MS_SYS_WAIT_WRITE);
      }
      return true;
    }
    if (n < 0 && errno == EBADF) {
      for (size_t i = 0; i < count; i++)
        if (fcntl(entries[i].fd, F_GETFD) < 0 && errno == EBADF) entries[i].got = entries[i].wants;
      return true;
    }
    return true;
  }
#endif
  (void)poll((struct pollfd *)entries, (nfds_t)count, -1);
  return true;
}

bool ms_sys_fd_readable_now(int fd) {
  struct pollfd entry = {.fd = fd, .events = POLLIN, .revents = 0};
  return poll(&entry, 1, 0) != 0;
}

bool ms_sys_fd_wait_readable(int fd, int64_t timeout_ns) {
  if (timeout_ns < 0) return false;
  enum { NS_PER_SEC = 1000000000 };
  const struct timespec timeout = {.tv_sec = (time_t)(timeout_ns / NS_PER_SEC),
                                   .tv_nsec = (long)(timeout_ns % NS_PER_SEC)};
#if defined(__linux__)
  struct pollfd entry = {.fd = fd, .events = POLLIN, .revents = 0};
  (void)ppoll(&entry, 1, &timeout, NULL);
  return true;
#elif defined(__APPLE__)
  if (fd < 0 || fd >= FD_SETSIZE) return false;
  fd_set readable;
  FD_ZERO(&readable);
  FD_SET(fd, &readable);
  (void)pselect(fd + 1, &readable, NULL, NULL, &timeout, NULL);
  return true;
#else
  (void)fd;
  (void)timeout;
  return false;
#endif
}

bool ms_sys_wake_open(int fds[2]) {
#if defined(__linux__)
  return pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0;
#else
  if (pipe(fds) != 0) return false;  // NOLINT(android-cloexec-pipe)
  for (int end = 0; end < 2; end++) {
    const int flags = fcntl(fds[end], F_GETFL);
    if (flags < 0 || fcntl(fds[end], F_SETFL, flags | O_NONBLOCK) != 0 || fcntl(fds[end], F_SETFD, FD_CLOEXEC) != 0) {
      ms_sys_wake_close(fds);
      return false;
    }
  }
  return true;
#endif
}

void ms_sys_wake_send(int write_fd) {
  const char byte = 1;
  (void)write(write_fd, &byte, 1);
}

void ms_sys_wake_drain(int read_fd) {
  char sink[64];
  while (read(read_fd, sink, sizeof sink) == (ssize_t)sizeof sink) {
  }
}

void ms_sys_wake_close(const int fds[2]) {
  (void)close(fds[0]);
  (void)close(fds[1]);
}

/* ---- faults, stack walking, reporting, standard streams ---- */

enum { ALTERNATE_STACK_BYTES = 64 << 10 };
static _Atomic(MsSysFaultFn) fault_callback;

static void on_fault(int number, siginfo_t *info, void *context) {
  (void)context;
  MsSysFaultFn const cb = atomic_load_explicit(&fault_callback, memory_order_acquire);
  if (cb != NULL) cb((uintptr_t)info->si_addr);
  struct sigaction def = {.sa_handler = SIG_DFL};
  (void)sigaction(number, &def, NULL);
}

bool ms_sys_fault_handler_install(MsSysFaultFn callback) {
  void *const mem = ms_sys_map_anon(ALTERNATE_STACK_BYTES);
  if (mem == NULL) return false;
  const stack_t stack = {.ss_sp = mem, .ss_size = ALTERNATE_STACK_BYTES};
  if (sigaltstack(&stack, NULL) != 0) {
    ms_sys_unmap(mem, ALTERNATE_STACK_BYTES);
    return false;
  }
  atomic_store_explicit(&fault_callback, callback, memory_order_release);
  struct sigaction action = {.sa_sigaction = on_fault, .sa_flags = SA_SIGINFO | SA_ONSTACK};
  sigemptyset(&action.sa_mask);
  return sigaction(SIGSEGV, &action, NULL) == 0 && sigaction(SIGBUS, &action, NULL) == 0;
}

static void write_all(int fd, MsSpan bytes) {
  for (size_t done = 0; done < bytes.len;) {
    const ssize_t n = write(fd, bytes.ptr + done, bytes.len - done);
    if (n <= 0) return;
    done += (size_t)n;
  }
}

void ms_sys_stderr_write(MsSpan bytes) { write_all(STDERR_FILENO, bytes); }

void ms_sys_fault_record_write(MsSpan bytes) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe)
  const char *const path = getenv("MS_FAULT_RECORD");
  if (path == NULL || path[0] == 0) return;
  const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) return;
  write_all(fd, bytes);
  (void)close(fd);
}

void ms_sys_exit_now(int status) { _exit(status); }

void ms_sys_ignore_broken_pipe(void) { (void)signal(SIGPIPE, SIG_IGN); }

void ms_sys_standard_streams_open(void) {
  for (int fd = 0; fd <= 2; fd++) {
    if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) continue;
    const int null = open("/dev/null", O_RDWR);
    if (null >= 0 && null != fd) (void)close(null);
  }
}

void ms_sys_stdout_prepare(void) {}

int ms_sys_stdout_write(MsSpan bytes) {
  for (size_t done = 0; done < bytes.len;) {
    const ssize_t n = write(STDOUT_FILENO, bytes.ptr + done, bytes.len - done);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return n < 0 ? errno : EIO;
    done += (size_t)n;
  }
  return 0;
}

bool ms_sys_frame_pointer_chain(void) { return true; }
void ms_sys_unwind(bool (*visit)(uintptr_t, void *), void *context, size_t max_frames) {
  (void)visit;
  (void)context;
  (void)max_frames;
}

/* ---- filesystem helpers ---- */

static struct timespec timespec_of(int64_t seconds, int64_t nanos) {
  nanos = nanos < 0 ? 0 : (nanos > 999999999 ? 999999999 : nanos);
  return (struct timespec){.tv_sec = (time_t)seconds, .tv_nsec = (long)nanos};
}

static int fs_uv_result(int ok) { return ok == 0 ? 0 : uv_translate_sys_error(errno); }

int ms_sys_fs_set_times(const char *path, int64_t as, int64_t an, int64_t ms, int64_t mn, bool follow) {
  const struct timespec times[2] = {timespec_of(as, an), timespec_of(ms, mn)};
  int rc = -1;
  do {
    rc = utimensat(AT_FDCWD, path, times, follow ? 0 : AT_SYMLINK_NOFOLLOW);
  } while (rc != 0 && errno == EINTR);
  return fs_uv_result(rc);
}

int ms_sys_fs_chmod_link(const char *path, uint32_t mode) {
#ifdef __APPLE__
  int rc = -1;
  do {
    rc = fchmodat(AT_FDCWD, path, (mode_t)mode, AT_SYMLINK_NOFOLLOW);
  } while (rc != 0 && errno == EINTR);
  return fs_uv_result(rc);
#else
  (void)path;
  (void)mode;
  return UV_ENOTSUP;
#endif
}

int ms_sys_fs_set_times_fd(int fd, int64_t as, int64_t an, int64_t ms, int64_t mn) {
  const struct timespec times[2] = {timespec_of(as, an), timespec_of(ms, mn)};
  int rc = -1;
  do {
    rc = futimens(fd, times);
  } while (rc != 0 && errno == EINTR);
  return fs_uv_result(rc);
}

int ms_sys_fs_try_lock(int fd, bool exclusive, bool *taken) {
  int rc = -1;
  do {
    rc = flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB);
  } while (rc != 0 && errno == EINTR);
  if (rc == 0) {
    *taken = true;
    return 0;
  }
  if (errno == EWOULDBLOCK) {
    *taken = false;
    return 0;
  }
  return uv_translate_sys_error(errno);
}

int ms_sys_fs_unlock(int fd) {
  int rc = -1;
  do {
    rc = flock(fd, LOCK_UN);
  } while (rc != 0 && errno == EINTR);
  return fs_uv_result(rc);
}

bool ms_sys_fs_waitable(int fd) {
  const uv_handle_type type = uv_guess_handle(fd);
  return type != UV_FILE && type != UV_UNKNOWN_HANDLE;
}

int ms_sys_fs_read_ready(int fd) {
  (void)fd;
  return -1;
}

int ms_sys_fs_clone_file(int output, int input) {
#ifdef __linux__
  enum { MS_FICLONE = 0x40049409 }; /* _IOW(0x94, 9, int); header has no stable spelling under musl */
  return fs_uv_result(ioctl(output, MS_FICLONE, input));
#else
  (void)output;
  (void)input;
  return UV_ENOTSUP;
#endif
}

bool ms_sys_fs_watch_recursive(void) {
#ifdef __APPLE__
  return true;
#else
  return false;
#endif
}

bool ms_sys_fs_watch_names_self(void) { return true; }
bool ms_sys_fs_watch_drops_batches(void) { return false; }

const char *ms_sys_fs_watch_ready_prefix(void) {
#ifdef __APPLE__
  return ".ms-watch-ready-";
#else
  return "";
#endif
}

int ms_sys_fs_redirect_null(int which) {
  const int null = open("/dev/null", O_RDWR | O_CLOEXEC);
  if (null < 0) return uv_translate_sys_error(errno);
  if (null == which) return fcntl(which, F_SETFD, 0) < 0 ? uv_translate_sys_error(errno) : 0;
  const int code = dup2(null, which) < 0 ? uv_translate_sys_error(errno) : 0;
  (void)close(null);
  return code;
}

int ms_sys_fs_refine_error(int code, const char *path, size_t length) {
  (void)path;
  (void)length;
  return code;
}

int ms_sys_fs_symlink(const char *target, const char *path) {
  uv_fs_t request;
  const int code = uv_fs_symlink(NULL, &request, target, path, 0, NULL);
  uv_fs_req_cleanup(&request);
  return code;
}

/* POSIX process state, child groups, and signal observers. */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <uv.h>

#include "base/alloc.h"
#include "runtime/sys/process.h"
#include "runtime/sys/sys.h"

#ifdef __APPLE__
typedef int MsGroupId;
typedef int MsGroupCount;
#else
typedef gid_t MsGroupId;
typedef size_t MsGroupCount;
#endif

enum { FIRST_GROUPS = 32, PASSWD_BUFFER = 1024, SLOTS = 32, PIPE_LIMIT = 65536 };

static int last_error(void) { return uv_translate_sys_error(errno); }

/* ---- identity and groups ---- */

int64_t ms_sys_process_identity(MsSysIdentity which) {
  switch (which) {
    case MS_SYS_ID_UID: return (int64_t)getuid();
    case MS_SYS_ID_GID: return (int64_t)getgid();
    case MS_SYS_ID_EUID: return (int64_t)geteuid();
    case MS_SYS_ID_EGID: return (int64_t)getegid();
  }
  return -1;
}

int ms_sys_process_groups(int64_t **list, size_t *count) {
  const int total = getgroups(0, NULL);
  if (total < 0) return last_error();
  gid_t *groups = ms_alloc(((size_t)total + 1) * sizeof *groups);
  const int got = getgroups(total, groups);
  if (got < 0) {
    const int err = last_error();
    ms_free(groups);
    return err;
  }
  int64_t *out = ms_alloc(((size_t)total + 1) * sizeof *out);
  for (int i = 0; i < got; i++) out[i] = (int64_t)groups[i];
  ms_free(groups);
  *list = out;
  *count = (size_t)got;
  return 0;
}

int ms_sys_process_set_groups(const int64_t *list, size_t count) {
  gid_t *groups = ms_alloc((count + 1) * sizeof *groups);
  for (size_t i = 0; i < count; i++) groups[i] = (gid_t)list[i];
  const int err = setgroups((MsGroupCount)count, groups) == 0 ? 0 : last_error();
  ms_free(groups);
  return err;
}

int ms_sys_process_set_identity(MsSysIdentity which, uint32_t id) {
  int status = -1;
  switch (which) {
    case MS_SYS_ID_UID: status = setuid((uid_t)id); break;
    case MS_SYS_ID_GID: status = setgid((gid_t)id); break;
    case MS_SYS_ID_EUID: status = seteuid((uid_t)id); break;
    case MS_SYS_ID_EGID: status = setegid((gid_t)id); break;
  }
  return status == 0 ? 0 : last_error();
}

static int primary_group(const char *name, gid_t *group) {
  const long hint = sysconf(_SC_GETPW_R_SIZE_MAX);
  size_t size = hint > 0 ? (size_t)hint : PASSWD_BUFFER;
  char *text = ms_alloc(size);
  struct passwd record, *entry = NULL;
  int status = getpwnam_r(name, &record, text, size, &entry);
  while (status == ERANGE) {
    size *= 2;
    text = ms_realloc(text, size);
    status = getpwnam_r(name, &record, text, size, &entry);
  }
  if (status == 0 && entry != NULL) *group = entry->pw_gid;
  ms_free(text);
  if (status != 0) return uv_translate_sys_error(status);
  return entry == NULL ? UV_ENOENT : 0;
}

int ms_sys_process_user_groups(const char *name, int64_t **list, size_t *count) {
  gid_t primary = 0;
  const int err = primary_group(name, &primary);
  if (err != 0) return err;
  int cap = FIRST_GROUPS;
  MsGroupId *ids = ms_alloc((size_t)cap * sizeof *ids);
  for (;;) {
    int found = cap;
    if (getgrouplist(name, (MsGroupId)primary, ids, &found) >= 0) {
      int64_t *out = ms_alloc(((size_t)found + 1) * sizeof *out);
      for (int i = 0; i < found; i++) out[i] = (int64_t)ids[i];
      ms_free(ids);
      *list = out;
      *count = (size_t)found;
      return 0;
    }
    cap = found > cap ? found : cap * 2;
    ids = ms_realloc(ids, (size_t)cap * sizeof *ids);
  }
}

/* ---- child groups & exec ---- */

struct MsSysGroup {
  pid_t pid;
};

static int host_signal(MsSysKill sig) {
  static const int numbers[MS_SYS_KILL_COUNT] = {
      [MS_SYS_KILL_HANGUP] = SIGHUP,     [MS_SYS_KILL_INTERRUPT] = SIGINT, [MS_SYS_KILL_QUIT] = SIGQUIT,
      [MS_SYS_KILL_TERMINATE] = SIGTERM, [MS_SYS_KILL_KILL] = SIGKILL,     [MS_SYS_KILL_STOP] = SIGSTOP,
      [MS_SYS_KILL_CONTINUE] = SIGCONT,  [MS_SYS_KILL_USER1] = SIGUSR1,    [MS_SYS_KILL_USER2] = SIGUSR2,
  };
  return numbers[sig];
}

int ms_sys_kill_send(int64_t pid, MsSysKill signal) { return uv_kill((int)pid, host_signal(signal)); }
int ms_sys_group_kill_send(MsSysGroup *g, MsSysKill signal) { return uv_kill(-(int)g->pid, host_signal(signal)); }

MsSysGroup *ms_sys_group_new(int64_t pid, void *process_handle) {
  (void)process_handle;
  MsSysGroup *g = ms_alloc(sizeof *g);
  g->pid = (pid_t)pid;
  return g;
}

void ms_sys_group_signal(MsSysGroup *g, bool force) {
  if (force || uv_kill(-(int)g->pid, SIGTERM) != 0) (void)uv_kill(-(int)g->pid, SIGKILL);
}

void ms_sys_group_kill(MsSysGroup *g) { (void)uv_kill(-(int)g->pid, SIGKILL); }
int64_t ms_sys_group_exit_code(const MsSysGroup *g, int64_t status, int signal) {
  (void)g;
  return signal != 0 ? -1 : status;
}

#ifdef __linux__
static int64_t high_water_mark(pid_t pid) {
  char path[64], line[256];
  (void)snprintf(path, sizeof path, "/proc/%lld/status", (long long)pid);
  FILE *file = fopen(path, "re");
  if (file == NULL) return 0;
  int64_t kb = 0;
  while (fgets(line, sizeof line, file) != NULL) {
    if (ms_span_starts_with_text(ms_span_of_text(line), "VmHWM:")) {
      kb = strtoll(line + 6, NULL, 10);
      break;
    }
  }
  (void)fclose(file);
  return kb * 1024;
}
#endif

static int64_t reaped_peak(void) {
  struct rusage usage;
  if (getrusage(RUSAGE_CHILDREN, &usage) != 0) return 0;
#ifdef __APPLE__
  return (int64_t)usage.ru_maxrss;
#else
  return (int64_t)usage.ru_maxrss * 1024;
#endif
}

int64_t ms_sys_group_peak_resident(const MsSysGroup *g, bool exited) {
#ifdef __linux__
  if (!exited) return high_water_mark(g->pid);
#else
  (void)g;
#endif
  return exited ? reaped_peak() : 0;
}

void ms_sys_group_free(MsSysGroup *g) { ms_free(g); }

int ms_sys_process_exec(const char *file, char *const *argv, char *const *env) {
  (void)execve(file, argv, env);
  return last_error();
}
bool ms_sys_process_can_exec(void) { return true; }

/* ---- signal observers ---- */

struct MsSysSignals {
  int read_fd, slot;
  uint64_t mask;
  bool stopped;
};

static atomic_int write_fd[SLOTS], observers[MS_SYS_SIGNAL_MAX + 1];
static atomic_uint_least64_t slot_mask[SLOTS];
static struct sigaction previous[MS_SYS_SIGNAL_MAX + 1];
static atomic_flag slots_ready = ATOMIC_FLAG_INIT;

static void ensure_slots(void) {
  if (!atomic_flag_test_and_set(&slots_ready)) {
    for (int i = 0; i < SLOTS; i++) atomic_store(&write_fd[i], -1);
  }
}

static void on_signal(int sig, siginfo_t *info, void *ctx) {
  const int saved = errno;
  /* Previous handler runs first so SIGINT/SIGTERM stop requests are recorded before the observer wakes. */
  const struct sigaction *before = &previous[sig];
  if ((before->sa_flags & SA_SIGINFO) != 0) {
    if (before->sa_sigaction != NULL) before->sa_sigaction(sig, info, ctx);
  } else if (before->sa_handler != SIG_DFL && before->sa_handler != SIG_IGN)
    before->sa_handler(sig);
  const uint8_t byte = (uint8_t)sig;
  const uint64_t bit = UINT64_C(1) << (sig - 1);
  for (int i = 0; i < SLOTS; i++) {
    const int fd = atomic_load(&write_fd[i]);
    if (fd >= 0 && (atomic_load(&slot_mask[i]) & bit) != 0) {
      const ssize_t w = write(fd, &byte, 1);
      (void)w;
    }
  }
  errno = saved;
}

static int install(int sig) {
  struct sigaction action = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO | SA_RESTART};
  sigemptyset(&action.sa_mask);
  return sigaction(sig, &action, &previous[sig]) == 0 ? 0 : last_error();
}

static void uninstall_below(uint64_t mask, int before) {
  for (int s = 1; s < before; s++) {
    if ((mask & (UINT64_C(1) << (s - 1))) != 0 && atomic_fetch_sub(&observers[s], 1) == 1)
      (void)sigaction(s, &previous[s], NULL);
  }
}

bool ms_sys_signal_valid(int64_t sig) {
  return sig >= 1 && sig <= MS_SYS_SIGNAL_MAX && sig != SIGKILL && sig != SIGSTOP;
}

int ms_sys_signals_open(uint64_t mask, size_t capacity, MsSysSignalNotify notify, void *ctx, MsSysSignals **out) {
  (void)notify;
  (void)ctx;
  ensure_slots();
  int fds[2];
  if (!ms_sys_wake_open(fds)) return last_error();
  int slot = -1;
  for (int i = 0; i < SLOTS && slot < 0; i++) {
    int free_slot = -1;
    if (atomic_compare_exchange_strong(&write_fd[i], &free_slot, fds[1])) slot = i;
  }
  if (slot < 0) {
    close(fds[0]);
    close(fds[1]);
    return MS_SYS_SIGNALS_FULL;
  }
#ifdef F_SETPIPE_SZ
  (void)fcntl(fds[1], F_SETPIPE_SZ, (int)(capacity < PIPE_LIMIT ? capacity : PIPE_LIMIT));
#else
  (void)capacity;
#endif
  for (int s = 1; s <= MS_SYS_SIGNAL_MAX; s++) {
    if ((mask & (UINT64_C(1) << (s - 1))) == 0) continue;
    const int err = atomic_fetch_add(&observers[s], 1) == 0 ? install(s) : 0;
    if (err != 0) {
      atomic_fetch_sub(&observers[s], 1);
      uninstall_below(mask, s);
      atomic_store(&write_fd[slot], -1);
      close(fds[0]);
      close(fds[1]);
      return err;
    }
  }
  MsSysSignals *obs = ms_alloc_zeroed(sizeof *obs);
  obs->read_fd = fds[0];
  obs->slot = slot;
  obs->mask = mask;
  atomic_store(&slot_mask[slot], mask);
  *out = obs;
  return 0;
}

size_t ms_sys_signals_take(MsSysSignals *obs, uint8_t *out, size_t cap) {
  const ssize_t n = read(obs->read_fd, out, cap);
  return n > 0 ? (size_t)n : 0;
}

int ms_sys_signals_fd(const MsSysSignals *obs) { return obs->read_fd; }
bool ms_sys_signals_pending(const MsSysSignals *obs) {
  (void)obs;
  return false;
}

void ms_sys_signals_stop(MsSysSignals *obs) {
  if (obs->stopped) return;
  obs->stopped = true;
  atomic_store(&slot_mask[obs->slot], 0);
  uninstall_below(obs->mask, MS_SYS_SIGNAL_MAX + 1);
  close(atomic_exchange(&write_fd[obs->slot], -1));
}

void ms_sys_signals_destroy(MsSysSignals *obs) {
  ms_sys_signals_stop(obs);
  close(obs->read_fd);
  ms_free(obs);
}
void ms_sys_signal_raise(int sig) { (void)sig; }
bool ms_sys_signal_self_by_raise(void) { return false; }

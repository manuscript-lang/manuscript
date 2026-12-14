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
#else
typedef gid_t MsGroupId;
#endif

enum { FIRST_GROUPS = 32, PASSWD_BUFFER = 1024 };

static int last_error(void) { return uv_translate_sys_error(errno); }

/* ---- groups of a named user ---- */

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

/* ---- signals ---- */

bool ms_sys_signal_valid(int64_t sig) {
  return sig >= 1 && sig <= MS_SYS_SIGNAL_MAX && sig != SIGKILL && sig != SIGSTOP;
}
bool ms_sys_signal_self_by_raise(void) { return false; }

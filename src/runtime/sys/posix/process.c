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
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "base/alloc.h"
#include "runtime/sys/process.h"
#include "runtime/sys/sys.h"

#ifdef __APPLE__
extern char **environ;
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

/* ---- child processes & wait4 per-child rusage ---- */

struct MsSysChild {
  pid_t pid;
  MsSysChildExitFn on_exit;
  void *ctx;
  struct MsSysChild *prev, *next;
};

static uv_signal_t g_sigchld;
static bool g_sigchld_init = false;
static MsSysChild *g_children = NULL;
static int g_active_children = 0;

static int host_signal(MsSysKill sig) {
  static const int numbers[MS_SYS_KILL_COUNT] = {
      [MS_SYS_KILL_HANGUP] = SIGHUP,     [MS_SYS_KILL_INTERRUPT] = SIGINT, [MS_SYS_KILL_QUIT] = SIGQUIT,
      [MS_SYS_KILL_TERMINATE] = SIGTERM, [MS_SYS_KILL_KILL] = SIGKILL,     [MS_SYS_KILL_STOP] = SIGSTOP,
      [MS_SYS_KILL_CONTINUE] = SIGCONT,  [MS_SYS_KILL_USER1] = SIGUSR1,    [MS_SYS_KILL_USER2] = SIGUSR2,
  };
  return numbers[sig];
}

int ms_sys_kill_send(int64_t pid, MsSysKill signal) { return uv_kill((int)pid, host_signal(signal)); }
int ms_sys_child_kill_send(MsSysChild *c, MsSysKill signal) { return uv_kill(-(int)c->pid, host_signal(signal)); }

void ms_sys_child_signal(MsSysChild *c, bool force) {
  if (force || uv_kill(-(int)c->pid, SIGTERM) != 0) (void)uv_kill(-(int)c->pid, SIGKILL);
}

void ms_sys_child_kill(MsSysChild *c) { (void)uv_kill(-(int)c->pid, SIGKILL); }
void ms_sys_child_free(MsSysChild *c) { ms_free(c); }

static void unlink_child(MsSysChild *c) {
  if (c->prev != NULL)
    c->prev->next = c->next;
  else
    g_children = c->next;
  if (c->next != NULL) c->next->prev = c->prev;
  c->prev = c->next = NULL;
  if (--g_active_children == 0) (void)uv_signal_stop(&g_sigchld);
}

static void on_sigchld(uv_signal_t *h, int signum) {
  (void)h;
  (void)signum;
  for (;;) {
    bool reaped_any = false;
    for (MsSysChild *cur = g_children; cur != NULL;) {
      MsSysChild *next = cur->next;
      int status = 0;
      struct rusage ru;
      pid_t r;
      do {
        r = wait4(cur->pid, &status, WNOHANG, &ru);
      } while (r < 0 && errno == EINTR);
      if (r == cur->pid) {
        unlink_child(cur);
        const int64_t code = WIFEXITED(status) ? (int64_t)WEXITSTATUS(status) : -1;
#ifdef __APPLE__
        const int64_t rss = (int64_t)ru.ru_maxrss;
#else
        const int64_t rss = (int64_t)ru.ru_maxrss * 1024;
#endif
        cur->on_exit(cur->ctx, code, rss);
        reaped_any = true;
        break;
      }
      cur = next;
    }
    if (!reaped_any) break;
  }
}

static void child_fail(int err_fd, int err) {
  ssize_t n;
  do {
    n = write(err_fd, &err, sizeof err);
  } while (n < 0 && errno == EINTR);
  _exit(127);
}

static void child_exec(const MsSysSpawnOpts *opts, int err_fd) {
  for (int sig = 1; sig < 32; sig++) {
    if (sig == SIGKILL || sig == SIGSTOP) continue;
    (void)signal(sig, SIG_DFL);
  }
  sigset_t empty;
  sigemptyset(&empty);
  (void)sigprocmask(SIG_SETMASK, &empty, NULL);
  (void)setsid();

  if (err_fd < 3) {
    const int moved = fcntl(err_fd, F_DUPFD_CLOEXEC, 3);
    if (moved < 0) child_fail(err_fd, errno);
    (void)close(err_fd);
    err_fd = moved;
  }

  int fds[3] = {opts->stdio_fd[0], opts->stdio_fd[1], opts->stdio_fd[2]};
  for (int s = 0; s < 3; s++) {
    if (fds[s] >= 0 && fds[s] < s) {
      const int duped = fcntl(fds[s], F_DUPFD_CLOEXEC, 3);
      if (duped < 0) child_fail(err_fd, errno);
      fds[s] = duped;
    }
  }
  for (int s = 0; s < 3; s++) {
    int src = fds[s];
    int close_src = -1;
    if (src < 0) {
      (void)close(s);
      src = open("/dev/null", s == 0 ? O_RDONLY : O_RDWR);
      if (src < 0) child_fail(err_fd, errno);
      close_src = src;
    }
    if (src == s) {
      if (close_src < 0 && fcntl(s, F_SETFD, 0) < 0) child_fail(err_fd, errno);
    } else if (dup2(src, s) < 0) {
      child_fail(err_fd, errno);
    }
    if (close_src < 0) {
      const int fl = fcntl(s, F_GETFL, 0);
      if (fl >= 0 && (fl & O_NONBLOCK) != 0 && fcntl(s, F_SETFL, fl & ~O_NONBLOCK) < 0) child_fail(err_fd, errno);
    }
    if (close_src >= 3) (void)close(close_src);
  }

  if (opts->cwd != NULL && chdir(opts->cwd) != 0) child_fail(err_fd, errno);
  if (opts->envp != NULL) environ = opts->envp;
  (void)execvp(opts->prog, opts->argv);
  child_fail(err_fd, errno);
}

static int set_cloexec(int fd) {
  const int fl = fcntl(fd, F_GETFD, 0);
  return fl < 0 ? -1 : fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

int ms_sys_child_spawn(void *uv_loop, const MsSysSpawnOpts *opts, MsSysChildExitFn on_exit, void *ctx,
                       MsSysChild **out_child, int64_t *out_pid) {
  uv_loop_t *loop = (uv_loop_t *)uv_loop;
  if (!g_sigchld_init) {
    const int init_rc = uv_signal_init(loop, &g_sigchld);
    if (init_rc != 0) return init_rc;
    g_sigchld_init = true;
  }
  const bool started_sig = g_active_children == 0;
  if (started_sig) {
    const int sig_rc = uv_signal_start(&g_sigchld, on_sigchld, SIGCHLD);
    if (sig_rc != 0) return sig_rc;
  }

  int errpipe[2];
  if (pipe(errpipe) != 0) {
    const int rc = last_error();
    if (started_sig) (void)uv_signal_stop(&g_sigchld);
    return rc;
  }
  if (set_cloexec(errpipe[0]) != 0 || set_cloexec(errpipe[1]) != 0) {
    const int rc = last_error();
    (void)close(errpipe[0]);
    (void)close(errpipe[1]);
    if (started_sig) (void)uv_signal_stop(&g_sigchld);
    return rc;
  }

  const pid_t pid = fork();
  if (pid < 0) {
    const int rc = last_error();
    (void)close(errpipe[0]);
    (void)close(errpipe[1]);
    if (started_sig) (void)uv_signal_stop(&g_sigchld);
    return rc;
  }
  if (pid == 0) {
    (void)close(errpipe[0]);
    child_exec(opts, errpipe[1]);
  }

  (void)close(errpipe[1]);
  int child_err = 0;
  size_t got = 0;
  while (got < sizeof child_err) {
    const ssize_t n = read(errpipe[0], (char *)&child_err + got, sizeof child_err - got);
    if (n == 0) break;
    if (n < 0) {
      if (errno == EINTR) continue;
      child_err = errno;
      got = sizeof child_err;
      break;
    }
    got += (size_t)n;
  }
  (void)close(errpipe[0]);

  if (got == sizeof child_err) {
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    if (started_sig) (void)uv_signal_stop(&g_sigchld);
    return uv_translate_sys_error(child_err);
  }

  MsSysChild *c = ms_alloc_zeroed(sizeof *c);
  c->pid = pid;
  c->on_exit = on_exit;
  c->ctx = ctx;
  c->next = g_children;
  if (g_children != NULL) g_children->prev = c;
  g_children = c;
  g_active_children++;
  *out_child = c;
  *out_pid = (int64_t)pid;
  return 0;
}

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

/* Windows process identity/groups, job-object child groups, and console-control signal observers. */
#include <uv.h>

#define PSAPI_VERSION 2 /* GetProcessMemoryInfo from kernel32 */
#include <windows.h>
#include <psapi.h>
#include <stdatomic.h>

#include "base/alloc.h"
#include "runtime/sys/process.h"

enum { SIGNAL_INT = 2, SIGNAL_KILL = 9, SIGNAL_TERM = 15 };

/* ---- groups of a named user ---- */

int ms_sys_process_user_groups(const char *n, int64_t **l, size_t *c) {
  (void)n;
  (void)l;
  (void)c;
  return UV_ENOTSUP;
}
int ms_sys_process_exec(const char *f, char *const *a, char *const *e) {
  (void)f;
  (void)a;
  (void)e;
  return UV_ENOTSUP;
}
bool ms_sys_process_can_exec(void) { return false; }

/* ---- child job-object groups ---- */

struct MsSysChild {
  uv_process_t uv_proc;
  int64_t pid;
  HANDLE job;
  HANDLE process;
  MsSysChildExitFn on_exit;
  void *ctx;
  int64_t exit_code;
  int64_t peak_rss;
  _Atomic(bool) terminated;
};

static void on_win_closed(uv_handle_t *h) {
  MsSysChild *c = (MsSysChild *)h->data;
  c->on_exit(c->ctx, c->exit_code, c->peak_rss);
}

static void on_win_failed_closed(uv_handle_t *h) { ms_free(h->data); }

static void on_win_exit(uv_process_t *p, int64_t status, int sig) {
  MsSysChild *c = (MsSysChild *)p->data;
  c->exit_code = sig != 0 || atomic_load(&c->terminated) ? -1 : status;
  PROCESS_MEMORY_COUNTERS counters = {.cb = sizeof counters};
  c->peak_rss = (c->process != NULL && GetProcessMemoryInfo(c->process, &counters, sizeof counters))
                    ? (int64_t)counters.PeakWorkingSetSize
                    : 0;
  uv_close((uv_handle_t *)p, on_win_closed);
}

int ms_sys_child_spawn(void *uv_loop, const MsSysSpawnOpts *opts, MsSysChildExitFn on_exit, void *ctx,
                       MsSysChild **out_child, int64_t *out_pid) {
  uv_loop_t *loop = (uv_loop_t *)uv_loop;
  MsSysChild *c = ms_alloc_zeroed(sizeof *c);
  c->on_exit = on_exit;
  c->ctx = ctx;
  c->uv_proc.data = c;

  uv_stdio_container_t stdio[3];
  for (int s = 0; s < 3; s++) {
    stdio[s] = (uv_stdio_container_t){.flags = opts->stdio_fd[s] >= 0 ? UV_INHERIT_FD : UV_IGNORE,
                                      .data.fd = opts->stdio_fd[s] >= 0 ? opts->stdio_fd[s] : 0};
  }
  const int rc = uv_spawn(loop, &c->uv_proc,
                          &(uv_process_options_t){.exit_cb = on_win_exit,
                                                  .file = opts->prog,
                                                  .args = opts->argv,
                                                  .env = opts->envp,
                                                  .cwd = opts->cwd,
                                                  .flags = UV_PROCESS_DETACHED,
                                                  .stdio_count = 3,
                                                  .stdio = stdio});
  if (rc != 0) {
    uv_close((uv_handle_t *)&c->uv_proc, on_win_failed_closed);
    return rc;
  }
  c->pid = c->uv_proc.pid;
  if (!DuplicateHandle(GetCurrentProcess(), c->uv_proc.process_handle, GetCurrentProcess(), &c->process, 0, FALSE,
                       DUPLICATE_SAME_ACCESS)) {
    c->process = NULL;
  }
  c->job = CreateJobObjectW(NULL, NULL);
  if (c->job != NULL) (void)AssignProcessToJobObject(c->job, c->uv_proc.process_handle);
  *out_child = c;
  *out_pid = c->pid;
  return 0;
}

typedef LONG(NTAPI *ProcessControl)(HANDLE);

static int suspend_or_resume(int64_t pid, bool suspend) {
  HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  ProcessControl ctrl =
      ntdll == NULL ? NULL
                    : (ProcessControl)(void *)GetProcAddress(ntdll, suspend ? "NtSuspendProcess" : "NtResumeProcess");
  if (ctrl == NULL) return UV_ENOTSUP;
  HANDLE proc = OpenProcess(PROCESS_SUSPEND_RESUME, FALSE, (DWORD)pid);
  if (proc == NULL) return GetLastError() == ERROR_INVALID_PARAMETER ? UV_ESRCH : UV_EACCES;
  const LONG status = ctrl(proc);
  (void)CloseHandle(proc);
  return status >= 0 ? 0 : UV_EPERM;
}

int ms_sys_kill_send(int64_t pid, MsSysKill signal) {
  switch (signal) {
    case MS_SYS_KILL_KILL: return uv_kill((int)pid, SIGNAL_KILL);
    case MS_SYS_KILL_TERMINATE: return uv_kill((int)pid, SIGNAL_TERM);
    case MS_SYS_KILL_INTERRUPT: return uv_kill((int)pid, SIGNAL_INT);
    case MS_SYS_KILL_STOP:
    case MS_SYS_KILL_CONTINUE: return suspend_or_resume(pid, signal == MS_SYS_KILL_STOP);
    default: return UV_ENOTSUP;
  }
}

int ms_sys_child_kill_send(MsSysChild *c, MsSysKill signal) {
  if (signal == MS_SYS_KILL_KILL || signal == MS_SYS_KILL_TERMINATE || signal == MS_SYS_KILL_INTERRUPT) {
    ms_sys_child_signal(c, true);
    return 0;
  }
  return ms_sys_kill_send(c->pid, signal);
}

void ms_sys_child_kill(MsSysChild *c) {
  if (c->job != NULL) (void)TerminateJobObject(c->job, 1);
}

void ms_sys_child_signal(MsSysChild *c, bool force) {
  (void)force;
  atomic_store(&c->terminated, true);
  ms_sys_child_kill(c);
  if (c->process != NULL) (void)TerminateProcess(c->process, 1);
}

void ms_sys_child_free(MsSysChild *c) {
  if (c->process != NULL) (void)CloseHandle(c->process);
  if (c->job != NULL) (void)CloseHandle(c->job);
  ms_free(c);
}

/* ---- signals ---- */

bool ms_sys_signal_self_by_raise(void) { return true; }
bool ms_sys_signal_valid(int64_t sig) { return sig >= 1 && sig <= MS_SYS_SIGNAL_MAX && sig != SIGNAL_KILL; }

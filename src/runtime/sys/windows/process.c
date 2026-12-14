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

struct MsSysGroup {
  int64_t pid;
  HANDLE job;
  HANDLE process;
  bool terminated;
};

MsSysGroup *ms_sys_group_new(int64_t pid, void *process_handle) {
  MsSysGroup *g = ms_alloc(sizeof *g);
  g->pid = pid;
  g->process = NULL;
  if (!DuplicateHandle(GetCurrentProcess(), process_handle, GetCurrentProcess(), &g->process, 0, FALSE,
                       DUPLICATE_SAME_ACCESS)) {
    g->process = NULL;
  }
  g->terminated = false;
  g->job = CreateJobObjectW(NULL, NULL);
  if (g->job != NULL) (void)AssignProcessToJobObject(g->job, process_handle);
  return g;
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

int ms_sys_group_kill_send(MsSysGroup *g, MsSysKill signal) {
  if (signal == MS_SYS_KILL_KILL || signal == MS_SYS_KILL_TERMINATE || signal == MS_SYS_KILL_INTERRUPT) {
    ms_sys_group_signal(g, true);
    return 0;
  }
  return ms_sys_kill_send(g->pid, signal);
}

void ms_sys_group_kill(MsSysGroup *g) {
  if (g->job != NULL) (void)TerminateJobObject(g->job, 1);
}

void ms_sys_group_signal(MsSysGroup *g, bool force) {
  (void)force;
  g->terminated = true;
  ms_sys_group_kill(g);
  if (g->process != NULL) (void)TerminateProcess(g->process, 1);
}

int64_t ms_sys_group_exit_code(const MsSysGroup *g, int64_t status, int signal) {
  return signal != 0 || g->terminated ? -1 : status;
}

int64_t ms_sys_group_peak_resident(const MsSysGroup *g, bool exited) {
  (void)exited;
  PROCESS_MEMORY_COUNTERS counters = {.cb = sizeof counters};
  if (g->process != NULL && GetProcessMemoryInfo(g->process, &counters, sizeof counters))
    return (int64_t)counters.PeakWorkingSetSize;
  return 0;
}

void ms_sys_group_free(MsSysGroup *g) {
  if (g->process != NULL) (void)CloseHandle(g->process);
  if (g->job != NULL) (void)CloseHandle(g->job);
  ms_free(g);
}

/* ---- signals ---- */

bool ms_sys_signal_self_by_raise(void) { return true; }
bool ms_sys_signal_valid(int64_t sig) { return sig >= 1 && sig <= MS_SYS_SIGNAL_MAX && sig != SIGNAL_KILL; }

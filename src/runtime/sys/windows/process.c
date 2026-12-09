/* Windows process identity/groups, job-object child groups, and console-control signal observers. */
#include <uv.h>

#define PSAPI_VERSION 2 /* GetProcessMemoryInfo from kernel32 */
#include <windows.h>
#include <psapi.h>
#include <stdatomic.h>

#include "base/alloc.h"
#include "runtime/sys/process.h"

enum { SLOTS = 32, SIGNAL_INT = 2, SIGNAL_KILL = 9, SIGNAL_TERM = 15, EVENT_KINDS = 2 };

/* ---- identity and groups ---- */

int64_t ms_sys_process_identity(MsSysIdentity which) {
  (void)which;
  return -1;
}
int ms_sys_process_groups(int64_t **l, size_t *c) {
  (void)l;
  (void)c;
  return UV_ENOTSUP;
}
int ms_sys_process_set_groups(const int64_t *l, size_t c) {
  (void)l;
  (void)c;
  return UV_ENOTSUP;
}
int ms_sys_process_set_identity(MsSysIdentity w, uint32_t id) {
  (void)w;
  (void)id;
  return UV_ENOTSUP;
}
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
  if (g->process != NULL && GetProcessMemoryInfo(g->process, &counters, sizeof counters)) {
    return (int64_t)counters.PeakWorkingSetSize;
  }
  return 0;
}

void ms_sys_group_free(MsSysGroup *g) {
  if (g->process != NULL) (void)CloseHandle(g->process);
  if (g->job != NULL) (void)CloseHandle(g->job);
  ms_free(g);
}

/* ---- console-control signal observers ---- */

struct MsSysSignals {
  int slot;
  uint64_t mask;
  atomic_bool stopped;
  MsSysSignalNotify notify;
  void *context;
};

static atomic_uint_least64_t slot_mask[SLOTS];
static atomic_uint pending[SLOTS][EVENT_KINDS];
static MsSysSignals *observer_of[SLOTS];
static atomic_int observers;

static void deliver(int signal_number) {
  const int idx = signal_number == SIGNAL_INT ? 0 : 1;
  const uint64_t bit = UINT64_C(1) << (signal_number - 1);
  for (int slot = 0; slot < SLOTS; slot++) {
    if ((atomic_load(&slot_mask[slot]) & bit) != 0) {
      atomic_fetch_add(&pending[slot][idx], 1);
      MsSysSignals *obs = observer_of[slot];
      if (obs != NULL) obs->notify(obs->context);
    }
  }
}

static BOOL WINAPI on_event(DWORD kind) {
  if (kind == CTRL_C_EVENT || kind == CTRL_BREAK_EVENT)
    deliver(SIGNAL_INT);
  else if (kind == CTRL_CLOSE_EVENT || kind == CTRL_LOGOFF_EVENT || kind == CTRL_SHUTDOWN_EVENT)
    deliver(SIGNAL_TERM);
  return FALSE;
}

void ms_sys_signal_raise(int sig) { deliver(sig); }
bool ms_sys_signal_self_by_raise(void) { return true; }
bool ms_sys_signal_valid(int64_t sig) { return sig >= 1 && sig <= MS_SYS_SIGNAL_MAX && sig != SIGNAL_KILL; }

int ms_sys_signals_open(uint64_t mask, size_t capacity, MsSysSignalNotify notify, void *ctx, MsSysSignals **out) {
  (void)capacity;
  int slot = -1;
  for (int i = 0; i < SLOTS && slot < 0; i++) {
    uint64_t free_slot = 0;
    if (atomic_compare_exchange_strong(&slot_mask[i], &free_slot, mask)) slot = i;
  }
  if (slot < 0) return MS_SYS_SIGNALS_FULL;
  for (int k = 0; k < EVENT_KINDS; k++) atomic_store(&pending[slot][k], 0);
  if (atomic_fetch_add(&observers, 1) == 0 && !SetConsoleCtrlHandler(on_event, TRUE)) {
    const DWORD err = GetLastError();
    atomic_fetch_sub(&observers, 1);
    atomic_store(&slot_mask[slot], 0);
    return uv_translate_sys_error((int)err);
  }
  MsSysSignals *obs = ms_alloc_zeroed(sizeof *obs);
  obs->slot = slot;
  obs->mask = mask;
  obs->notify = notify;
  obs->context = ctx;
  observer_of[slot] = obs;
  *out = obs;
  return 0;
}

size_t ms_sys_signals_take(MsSysSignals *obs, uint8_t *out, size_t cap) {
  static const uint8_t signals[EVENT_KINDS] = {SIGNAL_INT, SIGNAL_TERM};
  size_t count = 0;
  for (int k = 0; k < EVENT_KINDS; k++) {
    if ((obs->mask & (UINT64_C(1) << (signals[k] - 1))) == 0) continue;
    unsigned int waiting = atomic_load(&pending[obs->slot][k]);
    while (count < cap && waiting > 0) {
      if (atomic_compare_exchange_weak(&pending[obs->slot][k], &waiting, waiting - 1)) {
        out[count++] = signals[k];
        waiting = atomic_load(&pending[obs->slot][k]);
      }
    }
  }
  return count;
}

int ms_sys_signals_fd(const MsSysSignals *obs) {
  (void)obs;
  return -1;
}

bool ms_sys_signals_pending(const MsSysSignals *obs) {
  for (int k = 0; k < EVENT_KINDS; k++)
    if (atomic_load(&pending[obs->slot][k]) > 0) return true;
  return false;
}

void ms_sys_signals_stop(MsSysSignals *obs) {
  if (atomic_exchange(&obs->stopped, true)) return;
  atomic_store(&slot_mask[obs->slot], 0);
  obs->notify(obs->context);
  if (atomic_fetch_sub(&observers, 1) == 1) (void)SetConsoleCtrlHandler(on_event, FALSE);
}

void ms_sys_signals_destroy(MsSysSignals *obs) {
  ms_sys_signals_stop(obs);
  ms_free(obs);
}

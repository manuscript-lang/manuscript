/* The Windows half of the reactor: what libuv's loop does not cover for the scheduler.
 *
 * Sockets are libuv poll handles, as everywhere (reactor.c). A high-resolution timer lets bounded waits wake the
 * loop at finer resolution than libuv's whole system ticks (about 15 ms).
 * Compiled by the Windows legs only; the PR checks are Linux.
 */
#include <signal.h>

#include "base/alloc.h"
#include "runtime/io/reactor_internal.h"

#include <windows.h>

enum {
  SPIN_BELOW_NANOSECONDS = 1000000, /* the timer's own latency would overshoot a shorter wait */
  NANOSECONDS_PER_TICK = 100,       /* the unit of a waitable timer's due time */
};

typedef struct MsWindowsState {
  MsIoReactor *reactor;
  HANDLE timer; /* the high-resolution timer, NULL when the system has none */
  HANDLE timer_wait;
} MsWindowsState;

static MsWindowsState *state_of(const MsIoReactor *reactor) { return ms_io_reactor_platform(reactor); }

/* ---- the high-resolution timer ---- */

static VOID CALLBACK on_timer_signal(PVOID context, BOOLEAN timed_out) {
  (void)timed_out;
  (void)uv_async_send(context);
}

static void timer_open(MsWindowsState *state) {
  enum { CREATE_WAITABLE_TIMER_HIGH_RESOLUTION_FLAG = 0x2, TIMER_ALL_ACCESS_RIGHTS = 0x1F0003 };
  state->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION_FLAG, TIMER_ALL_ACCESS_RIGHTS);
  if (state->timer == NULL) {
    return; /* before Windows 10 1803: the caller falls back to a millisecond timer */
  }
  uv_async_t *const wake = ms_io_reactor_wake_handle(state->reactor);
  if (!RegisterWaitForSingleObject(&state->timer_wait, state->timer, on_timer_signal, wake, INFINITE, WT_EXECUTEDEFAULT)) {
    (void)CloseHandle(state->timer);
    state->timer = NULL;
  }
}

static void timer_close(MsWindowsState *state) {
  if (state->timer == NULL) {
    return;
  }
  (void)UnregisterWaitEx(state->timer_wait, INVALID_HANDLE_VALUE); /* returns after a running callback */
  (void)CloseHandle(state->timer);
  state->timer = NULL;
}

static void timer_arm(const MsWindowsState *state, int64_t nanoseconds) {
  LARGE_INTEGER due;
  const int64_t ticks = nanoseconds / NANOSECONDS_PER_TICK;
  due.QuadPart = -(ticks > 0 ? ticks : 1); /* a negative due time is relative */
  (void)SetWaitableTimer(state->timer, &due, 0, NULL, NULL, FALSE);
}

static int64_t now_nanoseconds(void) { return (int64_t)uv_hrtime(); }

bool ms_io_platform_wait(MsIoReactor *reactor, int64_t timeout_ns) {
  MsWindowsState *const state = state_of(reactor);
  uv_loop_t *const loop = ms_io_reactor_loop(reactor);
  if (timeout_ns < SPIN_BELOW_NANOSECONDS) {
    const int64_t deadline = now_nanoseconds() + timeout_ns;
    while (!ms_io_reactor_pending(reactor) && now_nanoseconds() < deadline) {
      (void)uv_run(loop, UV_RUN_NOWAIT);
    }
    return true;
  }
  if (state->timer == NULL) {
    return false;
  }
  timer_arm(state, timeout_ns);
  (void)uv_run(loop, UV_RUN_ONCE);
  (void)CancelWaitableTimer(state->timer); /* a wake for another reason must not leave a stale signal */
  return true;
}

int ms_io_platform_poll_init(uv_loop_t *loop, uv_poll_t *handle, int fd) {
  return uv_poll_init_socket(loop, handle, (uv_os_sock_t)fd); /* a Windows descriptor is a SOCKET */
}

/* ---- the reactor's hooks ---- */

bool ms_io_platform_open(MsIoReactor *reactor) {
  MsWindowsState *const state = ms_alloc_zeroed(sizeof *state);
  state->reactor = reactor;
  ms_io_reactor_set_platform(reactor, state);
  timer_open(state);
  return true;
}

void ms_io_platform_close(MsIoReactor *reactor) {
  MsWindowsState *const state = state_of(reactor);
  if (state == NULL) {
    return;
  }
  ms_io_reactor_set_platform(reactor, NULL);
  timer_close(state);
  ms_free(state);
}

/* Ctrl-C, Ctrl-Break, and console close, logoff and shutdown (which reach the program as SIGHUP). */
size_t ms_io_platform_stop_signals(const int **signals) {
  static const int watched[] = {SIGINT, SIGBREAK, SIGHUP, SIGTERM};
  *signals = watched;
  return sizeof watched / sizeof watched[0];
}

bool ms_io_platform_is_interrupt(int signal_number) { return signal_number == SIGINT || signal_number == SIGBREAK; }

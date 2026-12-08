/* start.c: process entry, CLI args, exit/stop hooks, worker configuration, and test/bench runtime support. */
#define _POSIX_C_SOURCE 200809L

#include "runtime/entry/entry.h"
#include "runtime/entry/test_support.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "abi/fault.h"
#include "base/alloc.h"
#include "base/env.h"
#include "base/file.h"
#include "base/fatal.h"
#include "base/map.h"
#include "base/ostext.h"
#include "runtime/core/alloc.h"
#include "runtime/core/cancel.h"
#include "runtime/core/fault.h"
#include "runtime/core/obj.h"
#include "runtime/core/pipe.h"
#include "runtime/core/promise.h"
#include "runtime/core/release.h"
#include "runtime/core/stats.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/core/watch.h"
#include "runtime/core/worker.h"
#include "runtime/io/reactor.h"
#include "runtime/io/stdout.h"
#include "runtime/io/stop.h"
#include "runtime/sys/sys.h"

enum {
  CLEANUP_GRACE_SECONDS = 30,
  MAX_MAIN_EXIT = 125,
  TASK_OUTCOME_CANCELLED = 2,
  MAX_EXIT_HOOKS = 8,
  STOP_HOOKS_MAX = 32,
  ENV_BYTES = 32,
  RECORD_MODE = 0644,
  EDGE_PAGE = 64 * 1024,
};

_Static_assert(sizeof(MsPollReady) == sizeof(MsIoReady), "the poller's ready entries are the reactor's");

MS_LIST_DEFINE(StringList, string_list, MsString)

typedef void (*StopFn)(void *argument);
typedef struct {
  _Atomic(StopFn) function;
  _Atomic(void *) argument;
} StopHook;

static void filling_marker(void *argument) { (void)argument; }

static int argument_count;
static const char *const *argument_values;
static MsExitHook exit_hooks[MAX_EXIT_HOOKS];
static StopHook stop_hooks[STOP_HOOKS_MAX];

static MsMainFn main_function;
static int64_t main_result;
static int64_t start_nanos;
static _Atomic uint8_t pending_signal;
static _Atomic int64_t test_timeout_ns = -1;
static _Atomic uint8_t bench_sink;

/* ---- CLI args & hooks ---- */

static void list_of_arguments(int first, MsList *out) {
  StringList list = {0};
  if (argument_values != NULL && argument_count > first) {
    string_list_reserve(&list, (size_t)(argument_count - first));
    for (int i = first; i < argument_count; i++) {
      string_list_push(&list, ms_string_from_span(ms_span_of_text(argument_values[i])));
    }
  }
  *out = *string_list_erased(&list);
}

void msrt_argv(MsList *out) { list_of_arguments(0, out); }
void msrt_args(MsList *out) { list_of_arguments(1, out); }
int64_t msrt_start_nanos(void) { return start_nanos; }
int64_t msrt_runtime_limit(void) { return ms_workers_limit(); }

void msrt_process_on_exit(MsExitHook hook) {
  for (size_t i = 0; i < MAX_EXIT_HOOKS; i++) {
    if (exit_hooks[i] == NULL) {
      exit_hooks[i] = hook;
      return;
    }
  }
}

static void run_exit_hooks(void) {
  for (size_t i = 0; i < MAX_EXIT_HOOKS; i++) {
    const MsExitHook hook = exit_hooks[i];
    exit_hooks[i] = NULL;
    if (hook != NULL) {
      hook();
    }
  }
}

static void stop_hooks_run(void) {
  for (size_t i = 0; i < STOP_HOOKS_MAX; i++) {
    const StopFn fn = atomic_load_explicit(&stop_hooks[i].function, memory_order_acquire);
    if (fn != NULL && fn != filling_marker) {
      fn(atomic_load_explicit(&stop_hooks[i].argument, memory_order_relaxed));
    }
  }
}

void *ms_on_stop_v1(StopFn function, void *argument) {
  for (size_t i = 0; i < STOP_HOOKS_MAX; i++) {
    StopFn expected = NULL;
    if (atomic_compare_exchange_strong_explicit(&stop_hooks[i].function, &expected, filling_marker,
                                                memory_order_acquire, memory_order_relaxed)) {
      atomic_store_explicit(&stop_hooks[i].argument, argument, memory_order_relaxed);
      atomic_store_explicit(&stop_hooks[i].function, function, memory_order_release);
      return &stop_hooks[i];
    }
  }
  return NULL;
}

/* ---- process lifecycle ---- */

static uint64_t environment_count(const char *name) {
  MsString value;
  if (!ms_env_get(name, &value)) {
    return 0;
  }
  const MsSpan text = ms_string_span(&value);
  uint64_t count = 0;
  for (size_t i = 0; i < text.len && text.ptr[i] >= '0' && text.ptr[i] <= '9' && count < UINT32_MAX; i++) {
    count = count * 10 + (uint64_t)(text.ptr[i] - '0');
  }
  ms_string_release(&value);
  return count;
}

uint8_t msrt_exit_frees(void) {
#ifdef MS_STATS
  return 1;
#else
  static _Atomic int cached = -1;
  int state = atomic_load_explicit(&cached, memory_order_relaxed);
  if (state < 0) {
    MsString value;
    state = ms_env_get("MS_FREE_AT_EXIT", &value) ? 1 : 0;
    if (state != 0) {
      ms_string_release(&value);
    }
    atomic_store_explicit(&cached, state, memory_order_relaxed);
  }
  return (uint8_t)state;
#endif
}

static void release_process_memory(void) {
  if (msrt_exit_frees() == 0) {
    return;
  }
  ms_watch_stop();
  ms_pipe_release_all();
  ms_release_run();
  ms_frames_release();
  ms_core_heap_report();
}

MS_NORETURN static void finish_process(int status) {
  ms_stdout_flush();
  run_exit_hooks();
  release_process_memory();
  ms_sys_exit_now(status);
}

MS_NORETURN static void end_incomplete(const char *message) {
  const MsSpan text = ms_span_of_text(message);
  ms_sys_stderr_write(text);
  ms_sys_stderr_write(ms_span_of_text("\n"));
  ms_fault_record_write(MS_FAULT_KIND_INCOMPLETE_CLEANUP, text, false, ms_span_of(NULL, 0));
  ms_sys_exit_now(ms_fault_exit_status(MS_FAULT_KIND_INCOMPLETE_CLEANUP));
}

static void on_stop(int signal_number) {
  uint8_t first = 0;
  if (!atomic_compare_exchange_strong(&pending_signal, &first, (uint8_t)signal_number)) {
    end_incomplete("incomplete cleanup: a second stop request arrived before cleanup finished");
  }
  ms_sched_stop_remote((uint8_t)signal_number);
  stop_hooks_run();
  ms_io_stop_arm(CLEANUP_GRACE_SECONDS);
}

static void on_grace_expired(void) {
  end_incomplete("incomplete cleanup: cleanup did not finish within 30s of the stop request");
}

static void hook_fault(MsFaultKind kind, const char *message) { ms_fault(kind, ms_span_of_text(message)); }
static void hook_exit(int status) { finish_process(status); }
static void hook_task_fault(const MsFaultText *message) {
  MsFaultText copy = ms_fault_text_clone(message);
  ms_fault_exit(&copy);
}
static int poll_watch(int fd, uint32_t events) { return (int)ms_io_watch(fd, events); }
static void poll_unwatch(int fd) { ms_io_unwatch(fd); }
static long poll_wait(int64_t timeout_ns, MsPollReady *out, size_t capacity) {
  size_t count = 0;
  return ms_io_wait(timeout_ns, (MsIoReady *)out, capacity, &count) ? (long)count : -1;
}
static void wake_reactor(void *argument) { ms_io_wake(argument); }
static const MsPollOps poll_ops = {.watch = poll_watch, .unwatch = poll_unwatch, .wait = poll_wait};

static MsSchedHooks scheduler_hooks(void) {
  MsSchedHooks hooks = {
    .fault = hook_fault, .exit_process = hook_exit, .flush_output = ms_stdout_flush, .task_fault = hook_task_fault};
  ms_promise_hooks(&hooks);
  return hooks;
}

static void main_task(void *argument) {
  (void)argument;
#ifdef MS_STATS
  ms_alloc_counts_reset();
#endif
  const int64_t value = main_function();
  if (ms_unwinding()) {
    return;
  }
  if (ms_cancel_flag() != 0) {
    ms_cancel_deliver();
    return;
  }
  if (value < 0 || value > MAX_MAIN_EXIT) {
    ms_fault(MS_FAULT_KIND_FAULT,
             ms_span_of_text("main exit code must be between 0 and 125; return 0 for success or a small positive Int "
                             "for failure (126 and above are reserved by shells)"));
  }
  main_result = value;
  if (msrt_exit_frees() != 0) {
    ms_task_unwind_others();
  }
}

static void report_overflow(uintptr_t address) {
  if (ms_task_stack_overflow_at(address)) {
    ms_fault_fatal(MS_FAULT_KIND_STACK_OVERFLOW,
                   ms_span_of_text("stack overflow: recursion too deep or stack frames too large"));
  }
}

MS_NODISCARD static bool open_poller(MsPollOps *poll, MsWakeFn *wake, void **wake_argument) {
  MsIoReactor *reactor = NULL;
  if (!ms_io_open(&reactor)) {
    return false;
  }
  *poll = poll_ops;
  *wake = wake_reactor;
  *wake_argument = reactor;
  return true;
}

static bool worker_setup(MsPollOps *poll, MsWakeFn *wake, void **wake_argument) {
  (void)ms_sys_fault_handler_install(report_overflow);
  return open_poller(poll, wake, wake_argument);
}
static void worker_finish(void) { ms_io_close(); }

#ifdef MS_STATS
static int64_t main_allocations, main_alloc_bytes;

static void report_stats(void) {
  release_process_memory();
  char line[512];
  if (getenv("MS_PARK_COUNT") != NULL) {
    (void)snprintf(line, sizeof line, "ms-rt parks: %llu\n", (unsigned long long)ms_stats_parks());
    ms_sys_stderr_write(ms_span_of_text(line));
  }
  (void)snprintf(line, sizeof line, "ms-rt live blocks at exit: %lld\n", (long long)ms_alloc_live_blocks());
  ms_sys_stderr_write(ms_span_of_text(line));
  ms_alloc_trace_report();
  uint64_t copies[4];
  ms_stats_copies(copies);
  (void)snprintf(line, sizeof line,
                 "ms-rt counts: allocs=%lld alloc_bytes=%lld list_copies=%llu list_copy_bytes=%llu "
                 "string_clones=%llu string_clone_bytes=%llu\n",
                 (long long)main_allocations, (long long)main_alloc_bytes, (unsigned long long)copies[0],
                 (unsigned long long)copies[1], (unsigned long long)copies[2], (unsigned long long)copies[3]);
  ms_sys_stderr_write(ms_span_of_text(line));
}
#endif

static void runtime_thread(void *argument) {
  (void)argument;
  (void)ms_sys_fault_handler_install(report_overflow);
  MsPollOps poll = {0};
  MsWakeFn wake = NULL;
  void *wake_arg = NULL;
  if (!open_poller(&poll, &wake, &wake_arg)) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT, ms_span_of_text("cannot open the event loop"));
  }
  const MsSchedHooks hooks = scheduler_hooks();
  ms_sched_set_hooks(&hooks, &poll);
  (void)ms_sched_attach(wake, wake_arg);
  ms_sched_set_stop_target();
  uint64_t wanted = environment_count("MS_THREADS");
  if (wanted == 0) {
    wanted = ms_sys_available_cores();
  }
  const MsWorkerEnv env = {.stress = environment_count("MS_SCHED_STRESS") != 0,
                           .limit = wanted > MS_MAX_ISOLATES ? MS_MAX_ISOLATES : (uint32_t)wanted,
                           .hooks = hooks,
                           .setup = worker_setup,
                           .finish = worker_finish};
  ms_workers_configure(&env);
  uint8_t outcome = 0;
  MsFaultText message = {0};
  if (ms_task_run_main(main_task, NULL, MS_SPAWN_FATAL, &outcome, &message) != MS_TASK_OK) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT, ms_span_of_text("cannot start the main task"));
  }
  ms_fault_text_free(&message);
  if (outcome == TASK_OUTCOME_CANCELLED) {
    main_result = atomic_load(&pending_signal) == MS_STOP_INTERRUPT ? MS_EXIT_INTERRUPT : MS_EXIT_TERMINATE;
  }
  ms_workers_shutdown();
  ms_io_stop_end();
  ms_sched_clear_stop_target();
  ms_sched_teardown();
  ms_io_close();
  ms_stdout_release();
#ifdef MS_STATS
  ms_alloc_counts(&main_allocations, &main_alloc_bytes);
#endif
}

int msrt_start(MsMainFn main_fn, const MsTables *tables, int argc, const char *const *argv) {
  ms_sys_standard_streams_open();
  ms_fault_install_base_hook();
  ms_map_set_unwinding(ms_unwinding);
  ms_obj_install_bounded_drop();
  ms_frames_install(tables);
  argv = (const char *const *)uv_setup_args(argc, (char **)(uintptr_t)argv);
  argument_count = argc;
  argument_values = argv;
  main_function = main_fn;
  start_nanos = ms_sys_monotonic_ns();
  if (!ms_io_stop_start(on_stop, on_grace_expired)) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT, ms_span_of_text("cannot watch for stop requests"));
  }
  ms_sys_ignore_broken_pipe();
  ms_sys_stdout_prepare();
  MsSysThread *const thread = ms_sys_thread_spawn(0, runtime_thread, NULL);
  if (thread == NULL) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT, ms_span_of_text("cannot start the main thread"));
  }
  ms_sys_thread_join(thread);
#ifdef MS_STATS
  report_stats();
#endif
  ms_stdout_flush();
  run_exit_hooks();
#ifndef MS_STATS
  release_process_memory();
#endif
  const int status = (int)main_result;
  const int32_t lost = ms_stdout_error();
  if (lost != 0 && status == 0) {
    ms_sys_stderr_write(ms_span_of_text("error: write to standard output: "));
    ms_sys_stderr_write(ms_span_of_text(strerror(lost)));
    ms_sys_stderr_write(ms_span_of_text("\n"));
    return 1;
  }
  return status;
}

/* ---- test & bench support ---- */

void msrt_test_deadline(bool on) {
  int64_t timeout = atomic_load_explicit(&test_timeout_ns, memory_order_relaxed);
  if (timeout < 0) {
    char text[ENV_BYTES];
    size_t size = sizeof text;
    timeout = 0;
    if (uv_os_getenv("MS_TEST_TIMEOUT_NS", text, &size) == 0) {
      char *end = NULL;
      const long long v = strtoll(text, &end, 10);
      if (end != text && *end == '\0' && v > 0) {
        timeout = v;
      }
    }
    atomic_store_explicit(&test_timeout_ns, timeout, memory_order_relaxed);
  }
  int64_t at = MS_NO_DEADLINE;
  if (on && timeout > 0) {
    const int64_t now = ms_sys_monotonic_ns();
    at = now > INT64_MAX - timeout ? MS_NO_DEADLINE : now + timeout;
  }
  (void)ms_task_set_defer_deadline(at);
}

void msrt_test_record(const MsString *path, const MsString *text) {
  MsOsText name = ms_os_text_new(ms_string_span(path));
  uv_fs_t req;
  const uv_file file =
      uv_fs_open(NULL, &req, name.ptr, UV_FS_O_WRONLY | UV_FS_O_CREAT | UV_FS_O_APPEND, RECORD_MODE, NULL);
  uv_fs_req_cleanup(&req);
  ms_os_text_free(&name);
  if (file < 0) {
    return;
  }
  const MsSpan data = ms_string_span(text);
  const uv_buf_t buf = uv_buf_init((char *)(uintptr_t)data.ptr, (unsigned int)data.len);
  (void)uv_fs_write(NULL, &req, file, &buf, 1, -1, NULL);
  uv_fs_req_cleanup(&req);
  (void)ms_file_close_fd(file);
}

void msrt_test_edge_string(const MsString *text, MsString *out) {
  const MsSpan bytes = ms_string_span(text);
  uint8_t *const region = bytes.len > EDGE_PAGE ? NULL : ms_sys_map_anon(2 * EDGE_PAGE);
  if (region == NULL || !ms_sys_commit(region, EDGE_PAGE) || !ms_sys_guard(region + EDGE_PAGE, EDGE_PAGE)) {
    ms_fatal(MS_FATAL_OUT_OF_MEMORY, "msrt_test_edge_string: no guard page");
  }
  uint8_t *const start = region + EDGE_PAGE - bytes.len;
  if (bytes.len > 0) {
    memcpy(start, bytes.ptr, bytes.len);
  }
  *out = ms_string_view(ms_span_of(start, bytes.len));
}

void msrt_test_capture_fault(int64_t id, MsString *out) {
  uint8_t *bytes = NULL;
  size_t length = 0;
  ms_test_take_fault((uint64_t)id, &bytes, &length);
  *out = length == 0 ? ms_string_empty() : ms_string_from_span(ms_span_of(bytes, length));
  ms_free(bytes);
}

void msstd_bench_sink(const MsShapeTable *table, const void *value) {
  (void)table;
  atomic_store_explicit(&bench_sink, *(const volatile uint8_t *)value, memory_order_relaxed);
}

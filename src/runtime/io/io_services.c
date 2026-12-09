/* io_services.c: blocking thread-pool jobs, process stop signals + grace timer, and buffered stdout + test captures. */
#define _POSIX_C_SOURCE 200809L

#include "runtime/io/io.h"
#include <errno.h>
#include <signal.h>
#include <stdatomic.h>
#include <uv.h>

#include "base/alloc.h"
#include "base/env.h"
#include "base/list.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/sys/spin.h"
#include "runtime/sys/sys.h"

/* ---- blocking pool ---- */
enum { DEFAULT_THREADS = 4, MAX_THREADS = 1024, ADMIT_BYTES = 64 * 1024 };
typedef enum { JOB_PENDING, JOB_DONE, JOB_ABANDONED } JobState;
typedef struct {
  uv_work_t request;
  MsPoolJobFn run, release;
  void *data;
  uint64_t token;
  _Atomic JobState state;
} PoolJob;
typedef struct Waiter {
  uint64_t token;
  struct Waiter *next;
} Waiter;
static struct {
  uv_once_t once;
  uv_mutex_t lock;
  uv_cond_t finished;
  Waiter *waiters_head, *waiters_tail;
  size_t threads, permits;
  _Atomic size_t finish_waiters;
} pool = {.once = UV_ONCE_INIT};
static _Thread_local bool on_pool;

static void pool_init(void) {
  uint64_t wanted = 0;
  MsString value;
  if (ms_env_get("UV_THREADPOOL_SIZE", &value)) {
    const MsSpan text = ms_string_span(&value);
    for (size_t i = 0; i < text.len && text.ptr[i] >= '0' && text.ptr[i] <= '9' && wanted <= MAX_THREADS; i++)
      wanted = wanted * 10 + (uint64_t)(text.ptr[i] - '0');
    ms_string_release(&value);
  }
  pool.threads = wanted > MAX_THREADS ? MAX_THREADS : (wanted > 0 ? (size_t)wanted : DEFAULT_THREADS);
  (void)uv_mutex_init(&pool.lock);
  (void)uv_cond_init(&pool.finished);
}
static void pool_ready(void) { uv_once(&pool.once, pool_init); }
bool ms_pool_on_thread(void) { return on_pool; }

static void on_work(uv_work_t *req) {
  PoolJob *j = req->data;
  on_pool = true;
  j->run(j->data);
  on_pool = false;
  JobState exp = JOB_PENDING;
  if (atomic_compare_exchange_strong(&j->state, &exp, JOB_DONE)) ms_token_post_remote(j->token, 1);
  if (atomic_load(&pool.finish_waiters) > 0) {
    uv_mutex_lock(&pool.lock);
    uv_cond_broadcast(&pool.finished);
    uv_mutex_unlock(&pool.lock);
  }
}
static void on_work_done(uv_work_t *req, int status) {
  PoolJob *j = req->data;
  if (status == 0 && atomic_load(&j->state) == JOB_ABANDONED) j->release(j->data);
  ms_free(j);
}

static PoolJob *pool_submit_or_inline(MsPoolJobFn run, MsPoolJobFn release, void *data) {
  pool_ready();
  MsIoReactor *const r = ms_io_reactor_current();
  if (r == NULL) {
    run(data);
    return NULL;
  }
  PoolJob *j = ms_alloc_zeroed(sizeof *j);
  j->token = ms_token_new(MS_TOKEN_REMOTE);
  j->run = run;
  j->release = release;
  j->data = data;
  j->request.data = j;
  if (uv_queue_work(ms_io_reactor_loop(r), &j->request, on_work, on_work_done) != 0) {
    (void)ms_token_free(j->token);
    ms_free(j);
    run(data);
    return NULL;
  }
  return j;
}

MsPoolWait ms_pool_run(MsPoolJobFn run, MsPoolJobFn release, void *data, int64_t timeout_ns) {
  PoolJob *j = pool_submit_or_inline(run, release, data);
  if (j == NULL) return MS_POOL_DONE;
  uint64_t val = 0;
  uint32_t got = 0;
  (void)ms_token_park(j->token, timeout_ns, &val, &got);
  if ((got & (MS_WAIT_TIMEOUT | MS_WAIT_CANCELLED)) != 0) {
    bool gave = uv_cancel((uv_req_t *)&j->request) == 0;
    if (gave) {
      (void)ms_token_free(j->token);
      release(data);
    } else {
      JobState exp = JOB_PENDING;
      if (atomic_compare_exchange_strong(&j->state, &exp, JOB_ABANDONED)) {
        (void)ms_token_free(j->token);
        gave = true;
      }
    }
    if (gave) return (got & MS_WAIT_CANCELLED) != 0 ? MS_POOL_CANCELLED : MS_POOL_TIMED_OUT;
  }
  (void)ms_token_free(j->token);
  if ((got & MS_WAIT_CANCELLED) != 0) {
    release(data);
    return MS_POOL_CANCELLED;
  }
  return MS_POOL_DONE;
}

MsPoolWait ms_pool_run_shielded(MsPoolJobFn run, void *data) {
  PoolJob *j = pool_submit_or_inline(run, NULL, data);
  if (j == NULL) return MS_POOL_DONE;
  uint64_t val = 0;
  uint32_t got = 0;
  (void)ms_token_park(j->token, -1, &val, &got);
  if ((got & MS_WAIT_CANCELLED) != 0) {
    uv_mutex_lock(&pool.lock);
    atomic_fetch_add(&pool.finish_waiters, 1);
    while (atomic_load(&j->state) != JOB_DONE) uv_cond_wait(&pool.finished, &pool.lock);
    atomic_fetch_sub(&pool.finish_waiters, 1);
    uv_mutex_unlock(&pool.lock);
  }
  (void)ms_token_free(j->token);
  return (got & MS_WAIT_CANCELLED) != 0 ? MS_POOL_CANCELLED : MS_POOL_DONE;
}

bool ms_pool_admit(size_t bytes, bool *cancelled) {
  *cancelled = false;
  if (bytes < ADMIT_BYTES || on_pool || ms_task_count() <= 1 || ms_task_others_stalled()) return false;
  pool_ready();
  uv_mutex_lock(&pool.lock);
  if (pool.permits < pool.threads) {
    pool.permits++;
    uv_mutex_unlock(&pool.lock);
    return true;
  }
  Waiter *w = ms_alloc_zeroed(sizeof *w);
  const uint64_t tok = (w->token = ms_token_new(MS_TOKEN_REMOTE));
  if (pool.waiters_tail != NULL)
    pool.waiters_tail->next = w;
  else
    pool.waiters_head = w;
  pool.waiters_tail = w;
  uv_mutex_unlock(&pool.lock);
  uint64_t val = 0;
  uint32_t got = 0;
  (void)ms_token_park(tok, -1, &val, &got);
  const bool canceled = (got & MS_WAIT_CANCELLED) != 0;
  bool granted = true;
  if (canceled) {
    uv_mutex_lock(&pool.lock);
    granted = true;
    for (Waiter *prev = NULL, *at = pool.waiters_head; at != NULL; prev = at, at = at->next) {
      if (at->token != tok) continue;
      if (prev != NULL)
        prev->next = at->next;
      else
        pool.waiters_head = at->next;
      if (pool.waiters_tail == at) pool.waiters_tail = prev;
      ms_free(at);
      granted = false;
      break;
    }
    uv_mutex_unlock(&pool.lock);
  }
  (void)ms_token_free(tok);
  if (canceled) {
    if (granted) ms_pool_release();
    *cancelled = true;
    return false;
  }
  return true;
}

void ms_pool_release(void) {
  uv_mutex_lock(&pool.lock);
  Waiter *next = pool.waiters_head;
  if (next != NULL) {
    pool.waiters_head = next->next;
    if (pool.waiters_head == NULL) pool.waiters_tail = NULL;
  } else if (pool.permits > 0)
    pool.permits--;
  uv_mutex_unlock(&pool.lock);
  if (next != NULL) {
    ms_token_post_remote(next->token, 1);
    ms_free(next);
  }
}

/* ---- stop signals & grace timer ---- */
enum { MS_PER_S = 1000, MAX_WATCHED_SIGNALS = 4 };
static struct {
  uv_loop_t loop;
  uv_signal_t signals[MAX_WATCHED_SIGNALS];
  size_t signal_count;
  uv_timer_t grace;
  uv_async_t arm_request, quit_request;
  uv_thread_t thread;
  MsStopFn on_stop;
  MsStopExpiredFn on_expired;
  _Atomic uint32_t arm_seconds;
  bool running;
} stop_state;

static int stop_request_of(int sig) {
#ifdef _WIN32
  return (sig == SIGINT || sig == SIGBREAK) ? MS_STOP_INTERRUPT : MS_STOP_TERMINATE;
#else
  return sig == SIGINT ? MS_STOP_INTERRUPT : MS_STOP_TERMINATE;
#endif
}
static void on_stop_signal(uv_signal_t *h, int sig) {
  (void)h;
  stop_state.on_stop(stop_request_of(sig));
}
void ms_io_stop_raise(int sig) {
  if (stop_state.running) stop_state.on_stop(stop_request_of(sig));
}
static void on_grace(uv_timer_t *h) {
  (void)h;
  stop_state.on_expired();
}
static void on_arm(uv_async_t *h) {
  (void)h;
  (void)uv_timer_start(&stop_state.grace, on_grace, (uint64_t)atomic_load(&stop_state.arm_seconds) * MS_PER_S, 0);
}
static void close_handles(size_t opened, bool grace, bool arm, bool quit) {
  for (size_t i = 0; i < opened; i++) uv_close((uv_handle_t *)&stop_state.signals[i], NULL);
  if (grace) uv_close((uv_handle_t *)&stop_state.grace, NULL);
  if (arm) uv_close((uv_handle_t *)&stop_state.arm_request, NULL);
  if (quit) uv_close((uv_handle_t *)&stop_state.quit_request, NULL);
}
static void on_quit(uv_async_t *h) {
  (void)h;
  close_handles(stop_state.signal_count, true, true, true);
}
static void stop_loop(void *arg) {
  (void)arg;
  (void)uv_run(&stop_state.loop, UV_RUN_DEFAULT);
}
static bool stop_abandon(size_t opened, bool grace, bool arm, bool quit) {
  close_handles(opened, grace, arm, quit);
  (void)uv_run(&stop_state.loop, UV_RUN_DEFAULT);
  (void)uv_loop_close(&stop_state.loop);
  return false;
}

bool ms_io_stop_start(MsStopFn on_stop, MsStopExpiredFn on_expired) {
  if (stop_state.running || uv_loop_init(&stop_state.loop) != 0) return false;
  stop_state.on_stop = on_stop;
  stop_state.on_expired = on_expired;
  atomic_store(&stop_state.arm_seconds, 0);
#ifdef _WIN32
  static const int watched[] = {SIGINT, SIGBREAK, SIGHUP, SIGTERM};
#else
  static const int watched[] = {SIGINT, SIGTERM};
#endif
  stop_state.signal_count = sizeof watched / sizeof watched[0];
  size_t opened = 0;
  for (; opened < stop_state.signal_count; opened++) {
    if (uv_signal_init(&stop_state.loop, &stop_state.signals[opened]) != 0)
      return stop_abandon(opened, false, false, false);
    if (uv_signal_start(&stop_state.signals[opened], on_stop_signal, watched[opened]) != 0)
      return stop_abandon(opened + 1, false, false, false);
  }
  if (uv_timer_init(&stop_state.loop, &stop_state.grace) != 0) return stop_abandon(opened, false, false, false);
  if (uv_async_init(&stop_state.loop, &stop_state.arm_request, on_arm) != 0)
    return stop_abandon(opened, true, false, false);
  if (uv_async_init(&stop_state.loop, &stop_state.quit_request, on_quit) != 0)
    return stop_abandon(opened, true, true, false);
  if (uv_thread_create(&stop_state.thread, stop_loop, NULL) != 0) return stop_abandon(opened, true, true, true);
  stop_state.running = true;
  return true;
}
void ms_io_stop_arm(uint32_t seconds) {
  atomic_store(&stop_state.arm_seconds, seconds);
  (void)uv_async_send(&stop_state.arm_request);
}
void ms_io_stop_end(void) {
  if (!stop_state.running) return;
  (void)uv_async_send(&stop_state.quit_request);
  (void)uv_thread_join(&stop_state.thread);
  (void)uv_loop_close(&stop_state.loop);
  stop_state.running = false;
}

/* ---- stdout + test captures ---- */
enum { OUT_BUFFER = 1 << 16 };
MS_LIST_DEFINE(ByteBuffer, byte_buffer, uint8_t)
typedef struct {
  uint64_t id;
  ByteBuffer text;
} Capture;
MS_LIST_DEFINE(CaptureList, capture_list, Capture)

static struct {
  uv_mutex_t lock;
  CaptureList list;
} captures;
static _Atomic int32_t first_error;
static atomic_uint_fast64_t next_capture = 1;
static MsSpin out_spin = MS_SPIN_INIT;
static uv_mutex_t out_io;
static uv_once_t out_once = UV_ONCE_INIT;
static atomic_bool out_ready;
static bool out_terminal;
static uint8_t out_buffer[OUT_BUFFER], out_staging[OUT_BUFFER];
static size_t out_length;
static _Atomic size_t out_pending;

static void out_init(void) {
  (void)uv_mutex_init(&out_io);
  (void)uv_mutex_init(&captures.lock);
  out_terminal = uv_guess_handle(1) == UV_TTY;
  atomic_store_explicit(&out_ready, true, memory_order_release);
}
static inline void out_ensure_ready(void) {
  if (!atomic_load_explicit(&out_ready, memory_order_acquire)) uv_once(&out_once, out_init);
}
static void note_failure(int code) {
  if (code != 0 && code != EPIPE) {
    int32_t none = 0;
    (void)atomic_compare_exchange_strong_explicit(&first_error, &none, code, memory_order_relaxed,
                                                  memory_order_relaxed);
  }
}
static void out_drain_locked(void) {
  ms_spin_lock(&out_spin);
  const size_t n = out_length;
  __builtin_memcpy(out_staging, out_buffer, n);
  out_length = 0;
  ms_spin_unlock(&out_spin);
  if (n > 0) {
    note_failure(ms_sys_stdout_write(ms_span_of(out_staging, n)));
    atomic_fetch_sub_explicit(&out_pending, n, memory_order_release);
  }
}
void ms_stdout_flush(void) {
  if (atomic_load_explicit(&out_pending, memory_order_acquire) == 0) return;
  out_ensure_ready();
  uv_mutex_lock(&out_io);
  out_drain_locked();
  uv_mutex_unlock(&out_io);
}
int32_t ms_stdout_error(void) { return atomic_load_explicit(&first_error, memory_order_relaxed); }

static void out_write(MsSpan bytes, MsSpan tail) {
  const uint64_t cap = ms_task_capture();
  if (cap != 0) {
    out_ensure_ready();
    bool found = false;
    uv_mutex_lock(&captures.lock);
    for (size_t i = 0; i < captures.list.len && !found; i++)
      if (captures.list.ptr[i].id == cap) {
        if (bytes.len > 0)
          __builtin_memcpy(byte_buffer_extend(&captures.list.ptr[i].text, bytes.len), bytes.ptr, bytes.len);
        if (tail.len > 0)
          __builtin_memcpy(byte_buffer_extend(&captures.list.ptr[i].text, tail.len), tail.ptr, tail.len);
        found = true;
      }
    uv_mutex_unlock(&captures.lock);
    if (found) return;
  }
  out_ensure_ready();
  const size_t length = bytes.len + tail.len;
  if (length >= OUT_BUFFER || out_terminal) {
    atomic_fetch_add_explicit(&out_pending, 1, memory_order_relaxed);
    uv_mutex_lock(&out_io);
    out_drain_locked();
    note_failure(ms_sys_stdout_write(bytes));
    note_failure(ms_sys_stdout_write(tail));
    atomic_fetch_sub_explicit(&out_pending, 1, memory_order_release);
    uv_mutex_unlock(&out_io);
    return;
  }
  if (length == 0) return;
  for (;;) {
    ms_spin_lock(&out_spin);
    if (length <= OUT_BUFFER - out_length) {
      if (bytes.len > 0) __builtin_memcpy(out_buffer + out_length, bytes.ptr, bytes.len);
      if (tail.len > 0) __builtin_memcpy(out_buffer + out_length + bytes.len, tail.ptr, tail.len);
      out_length += length;
      atomic_fetch_add_explicit(&out_pending, length, memory_order_release);
      ms_spin_unlock(&out_spin);
      return;
    }
    ms_spin_unlock(&out_spin);
    ms_stdout_flush();
  }
}

void ms_stdout_release(void) {
  ms_stdout_flush();
  if (atomic_load_explicit(&out_ready, memory_order_acquire)) {
    uv_mutex_lock(&captures.lock);
    for (size_t i = 0; i < captures.list.len; i++) byte_buffer_free(&captures.list.ptr[i].text);
    capture_list_free(&captures.list);
    uv_mutex_unlock(&captures.lock);
  }
  ms_test_release_faults();
}

void msrt_io_write_stdout(const MsString *text) { out_write(ms_string_span(text), (MsSpan){0}); }
void msrt_io_write_stdout_end(const MsString *text, const MsString *end) {
  out_write(ms_string_span(text), ms_string_span(end));
}
void msrt_io_write_stderr(const MsString *text) {
  ms_stdout_flush();
  ms_sys_stderr_write(ms_string_span(text));
}
void msrt_io_write_bytes_stdout(const MsList *bytes) { out_write(ms_span_of(bytes->ptr, bytes->len), (MsSpan){0}); }
void msrt_io_write_bytes_stderr(const MsList *bytes) {
  ms_stdout_flush();
  ms_sys_stderr_write(ms_span_of(bytes->ptr, bytes->len));
}

int64_t msrt_test_capture_new(void) {
  out_ensure_ready();
  const uint64_t id = atomic_fetch_add_explicit(&next_capture, 1, memory_order_relaxed);
  uv_mutex_lock(&captures.lock);
  capture_list_push(&captures.list, (Capture){.id = id});
  uv_mutex_unlock(&captures.lock);
  return (int64_t)id;
}
void msrt_test_capture_set(int64_t id) { ms_task_set_capture((uint64_t)id); }
int64_t msrt_test_capture_current(void) { return (int64_t)ms_task_capture(); }
void msrt_test_capture_take(int64_t id, MsString *out_text) {
  out_ensure_ready();
  ByteBuffer taken = {0};
  uv_mutex_lock(&captures.lock);
  for (size_t i = 0; i < captures.list.len; i++)
    if (captures.list.ptr[i].id == (uint64_t)id) {
      taken = captures.list.ptr[i].text;
      captures.list.ptr[i].text = (ByteBuffer){0};
      break;
    }
  uv_mutex_unlock(&captures.lock);
  *out_text = ms_string_from_span(ms_span_of(taken.ptr, taken.len));
  byte_buffer_free(&taken);
}
void msrt_test_capture_free(int64_t id) {
  out_ensure_ready();
  ms_test_drop_fault((uint64_t)id);
  uv_mutex_lock(&captures.lock);
  for (size_t i = 0; i < captures.list.len; i++)
    if (captures.list.ptr[i].id == (uint64_t)id) {
      byte_buffer_free(&captures.list.ptr[i].text);
      captures.list.ptr[i] = captures.list.ptr[--captures.list.len];
      break;
    }
  uv_mutex_unlock(&captures.lock);
}

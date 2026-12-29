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
#include "runtime/core/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"
#include "runtime/sys/spin.h"
#include "runtime/sys/sys.h"

/* ---- blocking pool ---- */
enum { DEFAULT_THREADS = 4, MAX_THREADS = 1024, ADMIT_BYTES = 64 * 1024 };
typedef enum { JOB_PENDING, JOB_RUNNING, JOB_DONE, JOB_ABANDONED } JobState;
typedef struct {
  uv_work_t request;
  MsPoolJobFn run, release;
  void *data;
  uint64_t token;
  _Atomic JobState state;
  _Atomic int refs;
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

static void pool_job_unref(PoolJob *j) {
  if (atomic_fetch_sub(&j->refs, 1) != 1) return;
  ms_token_free(j->token);
  ms_free(j);
}

static void on_work(uv_work_t *req) {
  PoolJob *j = req->data;
  JobState exp = JOB_PENDING;
  if (atomic_compare_exchange_strong(&j->state, &exp, JOB_RUNNING)) {
    on_pool = true;
    j->run(j->data);
    on_pool = false;
  }
  exp = JOB_RUNNING;
  if (atomic_compare_exchange_strong(&j->state, &exp, JOB_DONE)) ms_token_post_remote(j->token);
  if (atomic_load(&pool.finish_waiters) > 0) {
    uv_mutex_lock(&pool.lock);
    uv_cond_broadcast(&pool.finished);
    uv_mutex_unlock(&pool.lock);
  }
}
static void on_work_done(uv_work_t *req, int status) {
  (void)status;
  PoolJob *j = req->data;
  if (atomic_load(&j->state) == JOB_ABANDONED && j->release != NULL) j->release(j->data);
  pool_job_unref(j);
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
  atomic_init(&j->state, JOB_PENDING);
  atomic_init(&j->refs, 2);
  if (uv_queue_work(ms_io_reactor_loop(r), &j->request, on_work, on_work_done) != 0) {
    ms_token_free(j->token);
    ms_free(j);
    run(data);
    return NULL;
  }
  return j;
}

MsPoolWait ms_pool_run(MsPoolJobFn run, MsPoolJobFn release, void *data, int64_t timeout_ns) {
  PoolJob *j = pool_submit_or_inline(run, release, data);
  if (j == NULL) return MS_POOL_DONE;
  const uint32_t got = ms_token_park(j->token, timeout_ns);
  MsPoolWait outcome = MS_POOL_DONE;
  if ((got & (MS_WAIT_TIMEOUT | MS_WAIT_CANCELLED)) != 0) {
    JobState cur = atomic_load(&j->state);
    while (cur == JOB_PENDING || cur == JOB_RUNNING) {
      if (atomic_compare_exchange_weak(&j->state, &cur, JOB_ABANDONED)) {
        outcome = (got & MS_WAIT_CANCELLED) != 0 ? MS_POOL_CANCELLED : MS_POOL_TIMED_OUT;
        pool_job_unref(j);
        return outcome;
      }
    }
    if ((got & MS_WAIT_CANCELLED) != 0) {
      release(data);
      outcome = MS_POOL_CANCELLED;
    }
  }
  pool_job_unref(j);
  return outcome;
}

MsPoolWait ms_pool_run_interruptible(MsPoolJobFn run, MsPoolJobFn on_cancel, void *data) {
  PoolJob *j = pool_submit_or_inline(run, NULL, data);
  if (j == NULL) return MS_POOL_DONE;
  const uint32_t got = ms_token_park(j->token, -1);
  if (got != 0) {
    if (on_cancel != NULL) on_cancel(data);
    uv_mutex_lock(&pool.lock);
    atomic_fetch_add(&pool.finish_waiters, 1);
    while (atomic_load(&j->state) != JOB_DONE) {
      if (on_cancel != NULL) {
        (void)uv_cond_timedwait(&pool.finished, &pool.lock, 5000000ULL);
        if (atomic_load(&j->state) != JOB_DONE) {
          uv_mutex_unlock(&pool.lock);
          on_cancel(data);
          uv_mutex_lock(&pool.lock);
        }
      } else {
        uv_cond_wait(&pool.finished, &pool.lock);
      }
    }
    atomic_fetch_sub(&pool.finish_waiters, 1);
    uv_mutex_unlock(&pool.lock);
  }
  pool_job_unref(j);
  return (got & MS_WAIT_CANCELLED) != 0 ? MS_POOL_CANCELLED : MS_POOL_DONE;
}

MsPoolWait ms_pool_run_shielded(MsPoolJobFn run, void *data) { return ms_pool_run_interruptible(run, NULL, data); }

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
  const uint32_t got = ms_token_park(tok, -1);
  const bool aborted = got != 0;
  bool granted = true;
  if (aborted) {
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
  ms_token_free(tok);
  if (aborted) {
    if (granted) ms_pool_release();
    *cancelled = (got & MS_WAIT_CANCELLED) != 0;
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
    ms_token_post_remote(next->token);
    ms_free(next);
  }
}

/* ---- shared libuv service loop ---- */
static struct {
  uv_once_t once;
  uv_loop_t loop;
  uv_async_t wake;
  uv_mutex_t lock;
  MsServiceOp *head, *tail;
  uv_thread_t thread;
} svc = {.once = UV_ONCE_INIT};
static atomic_bool svc_started;

void *ms_service_loop(void) { return &svc.loop; }
bool ms_service_on_thread(void) {
  if (!atomic_load(&svc_started)) return false;
  const uv_thread_t self = uv_thread_self();
  return uv_thread_equal(&self, &svc.thread) != 0;
}
static void svc_op_unref(MsServiceOp *op) {
  if (atomic_fetch_sub(&op->references, 1) != 1) return;
  ms_free(op);
}
void ms_service_op_done(MsServiceOp *op, int status) {
  op->status = status;
  const bool heap = atomic_load_explicit(&op->references, memory_order_relaxed) != 0;
  if (op->token != 0)
    ms_token_post_remote(op->token);
  else if (op->sem != NULL)
    uv_sem_post((uv_sem_t *)op->sem);
  if (heap) svc_op_unref(op);
}
static void svc_drain(uv_async_t *h) {
  (void)h;
  for (;;) {
    uv_mutex_lock(&svc.lock);
    MsServiceOp *op = svc.head;
    svc.head = svc.tail = NULL;
    uv_mutex_unlock(&svc.lock);
    if (op == NULL) return;
    while (op != NULL) {
      MsServiceOp *next = op->next;
      op->next = NULL;
      op->start(op);
      op = next;
    }
  }
}
static void svc_run_loop(void *arg) {
  (void)arg;
  (void)uv_run(&svc.loop, UV_RUN_DEFAULT);
}
static void svc_shutdown_start(MsServiceOp *op) {
  (void)op;
  ms_sched_teardown();
  uv_close((uv_handle_t *)&svc.wake, NULL);
  uv_stop(&svc.loop);
}
static void svc_enqueue(MsServiceOp *op);
static void svc_release_all(void) {
  if (!atomic_exchange(&svc_started, false)) return;
  MsServiceOp stop = {.start = svc_shutdown_start};
  svc_enqueue(&stop);
  (void)uv_thread_join(&svc.thread);
  while (uv_run(&svc.loop, UV_RUN_NOWAIT) != 0) {
  }
  (void)uv_loop_close(&svc.loop);
  uv_mutex_destroy(&svc.lock);
}
typedef struct {
  MsServiceOp op;
  atomic_bool reached;
} SvcBarrier;
static void svc_barrier_start(MsServiceOp *op) { atomic_store(&((SvcBarrier *)op)->reached, true); }
static void svc_quiesce(void) {
  if (!atomic_load(&svc_started)) return;
  SvcBarrier b = {.op = {.start = svc_barrier_start}};
  svc_enqueue(&b.op);
  while (!atomic_load(&b.reached)) ms_sys_yield();
}
static void svc_start_loop(void) {
  atomic_store(&svc_started, true);
  ms_quiesce_at_thread_exit(svc_quiesce);
  ms_release_at_exit(svc_release_all);
  (void)uv_loop_init(&svc.loop);
  (void)uv_mutex_init(&svc.lock);
  (void)uv_async_init(&svc.loop, &svc.wake, svc_drain);
  (void)uv_thread_create(&svc.thread, svc_run_loop, NULL);
}
static void svc_enqueue(MsServiceOp *op) {
  uv_once(&svc.once, svc_start_loop);
  op->next = NULL;
  uv_mutex_lock(&svc.lock);
  if (svc.tail == NULL)
    svc.head = op;
  else
    svc.tail->next = op;
  svc.tail = op;
  uv_mutex_unlock(&svc.lock);
  (void)uv_async_send(&svc.wake);
}
void *ms_service_op_new(size_t size, void (*start)(MsServiceOp *)) {
  MsServiceOp *op = ms_alloc_zeroed(size);
  op->start = start;
  atomic_init(&op->references, 2);
  return op;
}
void ms_service_post(MsServiceOp *op) {
  atomic_fetch_sub(&op->references, 1);
  svc_enqueue(op);
}
int ms_service_run_sync(MsServiceOp *op) {
  if (ms_sched_can_park()) {
    const uint64_t tok = ms_token_new(MS_TOKEN_REMOTE);
    if (tok != 0) {
      op->token = tok;
      svc_enqueue(op);
      ms_token_park_shielded(tok);
      ms_token_free(tok);
      const int status = op->status;
      svc_op_unref(op);
      return status;
    }
  }
  uv_sem_t sem;
  (void)uv_sem_init(&sem, 0);
  op->sem = &sem;
  svc_enqueue(op);
  uv_sem_wait(&sem);
  uv_sem_destroy(&sem);
  const int status = op->status;
  svc_op_unref(op);
  return status;
}

/* ---- stop signals & grace timer (on ms_service_loop) ---- */
enum { MS_PER_S = 1000, MAX_WATCHED_SIGNALS = 4 };
static struct {
  uv_signal_t signals[MAX_WATCHED_SIGNALS];
  size_t signal_count;
  uv_timer_t grace;
  MsStopFn on_stop;
  MsStopExpiredFn on_expired;
  MsServiceOp *close_op;
  int close_status;
  size_t closing;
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
static void on_stop_handle_closed(uv_handle_t *h) {
  (void)h;
  if (--stop_state.closing == 0 && stop_state.close_op != NULL) {
    MsServiceOp *op = stop_state.close_op;
    stop_state.close_op = NULL;
    ms_service_op_done(op, stop_state.close_status);
  }
}
static void stop_start_op(MsServiceOp *op) {
#ifdef _WIN32
  static const int watched[] = {SIGINT, SIGBREAK, SIGHUP, SIGTERM};
#else
  static const int watched[] = {SIGINT, SIGTERM};
#endif
  uv_loop_t *loop = &svc.loop;
  stop_state.signal_count = sizeof watched / sizeof watched[0];
  size_t opened = 0;
  bool ok = true;
  for (; opened < stop_state.signal_count && ok; opened++) {
    if (uv_signal_init(loop, &stop_state.signals[opened]) != 0)
      ok = false;
    else if (uv_signal_start(&stop_state.signals[opened], on_stop_signal, watched[opened]) != 0) {
      opened++;
      ok = false;
    }
  }
  const bool grace = ok && uv_timer_init(loop, &stop_state.grace) == 0;
  if (ok && grace) {
    ms_service_op_done(op, 0);
    return;
  }
  stop_state.closing = opened + (grace ? 1 : 0);
  if (stop_state.closing == 0) {
    ms_service_op_done(op, -1);
    return;
  }
  stop_state.close_op = op;
  stop_state.close_status = -1;
  for (size_t i = 0; i < opened; i++) uv_close((uv_handle_t *)&stop_state.signals[i], on_stop_handle_closed);
  if (grace) uv_close((uv_handle_t *)&stop_state.grace, on_stop_handle_closed);
}
typedef struct {
  MsServiceOp op;
  uint32_t seconds;
} StopArmOp;
static void stop_arm_op(MsServiceOp *base) {
  StopArmOp *a = (StopArmOp *)base;
  if (stop_state.running) (void)uv_timer_start(&stop_state.grace, on_grace, (uint64_t)a->seconds * MS_PER_S, 0);
  ms_service_op_done(base, 0);
}
static void stop_end_op(MsServiceOp *op) {
  stop_state.closing = stop_state.signal_count + 1;
  stop_state.close_op = op;
  stop_state.close_status = 0;
  for (size_t i = 0; i < stop_state.signal_count; i++)
    uv_close((uv_handle_t *)&stop_state.signals[i], on_stop_handle_closed);
  uv_close((uv_handle_t *)&stop_state.grace, on_stop_handle_closed);
}

static int svc_run_stack_op(void (*start)(MsServiceOp *)) {
  uv_sem_t sem;
  (void)uv_sem_init(&sem, 0);
  MsServiceOp op = {.start = start, .sem = &sem};
  svc_enqueue(&op);
  uv_sem_wait(&sem);
  uv_sem_destroy(&sem);
  return op.status;
}

bool ms_io_stop_start(MsStopFn on_stop, MsStopExpiredFn on_expired) {
  if (stop_state.running) return false;
  stop_state.on_stop = on_stop;
  stop_state.on_expired = on_expired;
  stop_state.running = svc_run_stack_op(stop_start_op) == 0;
  return stop_state.running;
}
void ms_io_stop_arm(uint32_t seconds) {
  StopArmOp *op = ms_service_op_new(sizeof *op, stop_arm_op);
  op->seconds = seconds;
  ms_service_post(&op->op);
}
void ms_io_stop_end(void) {
  if (!stop_state.running) return;
  stop_state.running = false;
  (void)svc_run_stack_op(stop_end_op);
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

void ms_stdout_write(MsSpan bytes) { out_write(bytes, (MsSpan){0}); }
void msrt_io_write_stdout_end(const MsString *text, const MsString *end) {
  out_write(ms_string_span(text), ms_string_span(end));
}
void msrt_io_write_stderr(const MsString *text) {
  ms_stdout_flush();
  ms_sys_stderr_write(ms_string_span(text));
}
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

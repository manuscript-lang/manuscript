/* alloc.c: heap report, stats counters, bounded MsObj/deep drop, exit/quiesce hooks, and C ABI helpers. */
#include "runtime/core/alloc.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

#include "base/fatal.h"
#include "runtime/core/fault.h"
#include "runtime/core/scheduler.h"
#include "runtime/core/task.h"
#include "runtime/core/unwind.h"
#include "runtime/sys/spin.h"

/* ---- heap & ops counters ---- */

static _Atomic int64_t ops_count;

/* MS_HEAP_STATS=1: the live bytes at exit, as `allocated: <bytes>` on standard error (tools/e2e/cli.ms reads it).
 * The count starts before main so it covers every block the program makes. */
static bool report_requested;
__attribute__((constructor(101))) static void read_heap_report_request(void) {
  report_requested = getenv("MS_HEAP_STATS") != NULL;  // NOLINT(concurrency-mt-unsafe): runs before main
  if (report_requested) ms_alloc_track_live();
}

void ms_core_heap_report(void) {
  if (!report_requested) return;
  (void)fprintf(stderr, "allocated: %lld\n", (long long)ms_alloc_live_bytes());
  report_requested = false;
}

void *msrt_alloc(size_t size) { return ms_alloc(size); }
void *msrt_realloc(void *block, size_t size) { return ms_realloc(block, size); }
void msrt_free(void *block) { ms_free(block); }
void msrt_ops_add(int64_t count) { atomic_fetch_add_explicit(&ops_count, count, memory_order_relaxed); }
typedef struct {
  int64_t allocations, allocated_bytes, operations;
} MsRuntimeCounts;
_Static_assert(sizeof(MsRuntimeCounts) == 24, "RuntimeCounts layout");

void msstd_core_runtime_counts(MsRuntimeCounts *out) {
  int64_t allocations = 0, bytes = 0;
  ms_alloc_counts(&allocations, &bytes);
  *out = (MsRuntimeCounts){.allocations = allocations,
                           .allocated_bytes = bytes,
                           .operations = atomic_load_explicit(&ops_count, memory_order_relaxed)};
}

/* ---- MS_STATS counters ---- */

#ifdef MS_STATS
#include <stdlib.h>

static _Atomic uint64_t stats_parks;
static _Atomic uint64_t stats_copies[4];
static _Thread_local bool stats_internal_park;

static uint64_t stats_target(void) {
  static _Atomic uint64_t val = 0;
  uint64_t known = atomic_load_explicit(&val, memory_order_relaxed);
  if (known == 0) {
    const char *text = getenv("MS_CANCEL_AT_PARK");
    known = text != NULL ? strtoull(text, NULL, 10) : 0;
    known = known == 0 ? UINT64_MAX : known;
    atomic_store_explicit(&val, known, memory_order_relaxed);
  }
  return known;
}

void ms_stats_park_internal(bool on) { stats_internal_park = on; }

bool ms_stats_park(void) {
  if (stats_internal_park) {
    stats_internal_park = false;
    return false;
  }
  const bool hit = atomic_fetch_add_explicit(&stats_parks, 1, memory_order_relaxed) + 1 == stats_target();
  if (!hit || (ms_task_running()->flags & MS_TASK_FLAG_BORN_SHIELDED) != 0) return false;
  ms_cancel_set_task(1);
  return !ms_shielded();
}

uint64_t ms_stats_parks(void) { return atomic_load_explicit(&stats_parks, memory_order_relaxed); }

void ms_stats_copy(int kind, size_t bytes) {
  atomic_fetch_add_explicit(&stats_copies[kind * 2], 1, memory_order_relaxed);
  atomic_fetch_add_explicit(&stats_copies[kind * 2 + 1], bytes, memory_order_relaxed);
}

void ms_stats_copies(uint64_t out[4]) {
  for (int i = 0; i < 4; i++) out[i] = atomic_load_explicit(&stats_copies[i], memory_order_relaxed);
}
#endif

/* ---- bounded MsObj drop ---- */

enum { MAX_OBJ_DROP_DEPTH = 4096, DEEP_DROP_LIMIT = 256, RELEASE_MAX = 16 };

static _Thread_local MsObjDropState tls_obj_drops;

static inline MsObjDropState *obj_drop_state(void) {
  MsSched *const sched = ms_thread_sched;
  return sched != NULL && sched->current != NULL ? &sched->current->obj_drops : &tls_obj_drops;
}

_Static_assert(sizeof(void *) == sizeof(void (*)(void)), "the clone slot links the pending list");

static void run_obj_drop(MsObj *object) {
  if (object->drop == NULL) ms_fault_text(MS_FAULT_KIND_FAULT, "object without drop");
  object->drop(object);
}

MsObj *msrt_obj_clone(MsObj *object) {
  if (object == NULL) return NULL;
  if (object->clone == NULL) ms_fault_text(MS_FAULT_KIND_FAULT, "copy of a value that has one owner");
  return object->clone(object);
}

void msrt_obj_drop(MsObj *object) {
  if (object == NULL) return;
  MsObjDropState *const state = obj_drop_state();
  if (state->depth >= MAX_OBJ_DROP_DEPTH) {
    if (state->count == state->capacity) {
      state->capacity = state->capacity == 0 ? 16 : state->capacity * 2;
      state->pending = ms_realloc(state->pending, state->capacity * sizeof(MsObj *));
    }
    state->pending[state->count++] = object;
    return;
  }
  state->depth++;
  run_obj_drop(object);
  if (--state->depth != 0) return;
  while (state->count > 0) {
    MsObj *const next = state->pending[--state->count];
    state->depth = 1;
    run_obj_drop(next);
    state->depth = 0;
  }
}

void ms_obj_install_bounded_drop(void) { ms_obj_install_drop(msrt_obj_drop); }

/* ---- bounded-stack deep data drop & copy ---- */

static _Thread_local MsDropQueueState tls_drop_queue;

static inline MsDropQueueState *drop_queue_state(void) {
  MsSched *const sched = ms_thread_sched;
  return sched != NULL && sched->current != NULL ? &sched->current->drop_queue : &tls_drop_queue;
}

int64_t msrt_drop_enter(void) {
  MsDropQueueState *const q = drop_queue_state();
  if (q->depth >= DEEP_DROP_LIMIT) return 1;
  q->depth++;
  return 0;
}

void msrt_drop_defer(void (*run)(uint8_t *block), uint8_t *block) {
  MsDropQueueState *const q = drop_queue_state();
  if (q->count == q->capacity) {
    q->capacity = q->capacity == 0 ? 16 : q->capacity * 2;
    q->pending = ms_realloc(q->pending, q->capacity * sizeof(MsParkedDrop));
  }
  q->pending[q->count++] = (MsParkedDrop){run, block};
}

void msrt_drop_leave(void) {
  MsDropQueueState *const q = drop_queue_state();
  q->depth = q->depth > 0 ? q->depth - 1 : 0;
  if (q->depth != 0 || q->draining) return;
  q->draining = true;
  while (q->count > 0) {
    const MsParkedDrop p = q->pending[--q->count];
    p.run(p.block);
    ms_free(p.block);
  }
  q->draining = false;
}

void ms_drop_queue_release(void) {
  ms_free(tls_obj_drops.pending);
  __builtin_memset(&tls_obj_drops, 0, sizeof tls_obj_drops);
  ms_free(tls_drop_queue.pending);
  __builtin_memset(&tls_drop_queue, 0, sizeof tls_drop_queue);
}

typedef struct {
  void (*copy)(const uint8_t *src, uint8_t *dst);
  const uint8_t *src;
  uint8_t *dst;
} GrownCopy;

static void run_grown_copy(void *block) {
  const GrownCopy *g = block;
  g->copy(g->src, g->dst);
}

void msrt_slot_copy_grown(void (*copy)(const uint8_t *src, uint8_t *dst), const uint8_t *src, uint8_t *dst) {
  GrownCopy block = {copy, src, dst};
  msrt_task_grow(run_grown_copy, &block);
}

/* ---- release & quiesce registries ---- */

typedef struct {
  MsSpin lock;
  MsReleaseFn fns[RELEASE_MAX];
  size_t count;
} FnRegistry;

static FnRegistry release_reg = {.lock = MS_SPIN_INIT};
static FnRegistry quiesce_reg = {.lock = MS_SPIN_INIT};

static void register_hook(FnRegistry *reg, MsReleaseFn fn, const char *overflow_msg) {
  ms_spin_lock(&reg->lock);
  for (size_t i = 0; i < reg->count; i++) {
    if (reg->fns[i] == fn) {
      ms_spin_unlock(&reg->lock);
      return;
    }
  }
  if (reg->count == RELEASE_MAX) {
    ms_spin_unlock(&reg->lock);
    ms_fatal(MS_FATAL_INVARIANT, overflow_msg);
  }
  reg->fns[reg->count++] = fn;
  ms_spin_unlock(&reg->lock);
}

void ms_release_at_exit(MsReleaseFn release) { register_hook(&release_reg, release, "too many release functions"); }
void ms_quiesce_at_thread_exit(MsReleaseFn quiesce) {
  register_hook(&quiesce_reg, quiesce, "too many quiesce functions");
}

void ms_release_run(void) {
  for (;;) {
    ms_spin_lock(&release_reg.lock);
    const MsReleaseFn fn = release_reg.count == 0 ? NULL : release_reg.fns[--release_reg.count];
    ms_spin_unlock(&release_reg.lock);
    if (fn == NULL) return;
    fn();
  }
}

void ms_quiesce_run(void) {
  ms_spin_lock(&quiesce_reg.lock);
  const size_t count = quiesce_reg.count;
  MsReleaseFn fns[RELEASE_MAX];
  for (size_t i = 0; i < count; i++) fns[i] = quiesce_reg.fns[i];
  ms_spin_unlock(&quiesce_reg.lock);
  for (size_t i = 0; i < count; i++) fns[i]();
}

/* ---- C ABI helpers ---- */

int32_t msrt_c_errno(void) { return (int32_t)errno; }
uint32_t msrt_c_last_error(void) {
#ifdef _WIN32
  return (uint32_t)GetLastError();
#else
  return (uint32_t)errno;
#endif
}

void msrt_c_callback_enter(void) {
  if (ms_sched_if_any() == NULL) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT,
                   ms_span_of_text("a C callback ran on a thread the Manuscript runtime does not own"));
  }
}

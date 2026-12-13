/* promise_table.h: shared table layout and internal prototypes for promise{,_end,_wait}.c. */
#ifndef MS_RUNTIME_CORE_PROMISE_TABLE_H
#define MS_RUNTIME_CORE_PROMISE_TABLE_H

#include "runtime/core/promise.h"

#include <stdatomic.h>

#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/scheduler.h"

enum PromiseState {
  STATE_FREE = 0,
  STATE_PENDING,
  STATE_OK,
  STATE_ERROR,
  STATE_FAILED,
  STATE_CANCELLED,
  STATE_TAKEN,
};

enum {
  FLAG_REMOTE_WAKE = 1,
  FLAG_HELD = 2,
  FLAG_HELD_ERROR = 4,
  FLAG_DEFERRED = 8,
  FLAG_TIMED_OUT = 16,
  FLAG_STOPPED = 32,
  FLAG_GROUPED = 64,
  FLAG_QUEUED = 128,
  FLAG_REMOTE = 256,
  FLAG_WANT_CANCEL = 512,
  FLAG_WATCHED = 1024,
  FLAG_SPREAD = 2048,
  FLAG_LISTENING = 4096,
};

enum PromiseMail {
  MAIL_STARTED = 1,
  MAIL_DONE,
  MAIL_ENDED,
  MAIL_CANCEL,
};

#define GENERATION_MASK 0xffffffu /* 24 bits: `isolate << 56 | generation << 32 | (row + 1)` */
#define ISOLATE_SHIFT 56
#define NO_TIME INT64_MAX

enum {
  PROMISE_CHUNK_SHIFT = 9,
  PROMISE_CHUNK_SIZE = 1u << PROMISE_CHUNK_SHIFT,
  PROMISE_CHUNK_MASK = PROMISE_CHUNK_SIZE - 1u,
  PROMISE_CHUNKS = 1024,
};

typedef struct Hot {
  _Atomic uint8_t state;
  _Atomic uint16_t flags;
  _Atomic uint32_t generation;
  uint64_t token;
} Hot;

enum { PROMISE_SMALL_WORDS = 3 };

typedef struct Cold {
  uint8_t *result;
  uint64_t small[PROMISE_SMALL_WORDS];
  const MsTypeDesc *desc;
  MsObj *closure;
  MsTaskHandle task;
  MsTaskHandle creator;
  uint64_t started_at;
  int64_t deadline;
  int64_t limit;
  MsPromiseRetry retry;
  uintptr_t retry_state;
  int64_t pipe;
  MsFaultText report;
  int64_t cancel;
  uint64_t queue_sequence;
  uint32_t next_started;
  uint32_t prev_started;
  uint32_t runner;
  uint32_t group; /* wait group id while FLAG_GROUPED */
  uint32_t group_tag;
  uint32_t cancel_next; /* cancel-switch listener links while FLAG_LISTENING, 1-based rows */
  uint32_t cancel_prev;
  bool small_result;
  MsTaskHandle runner_task;
  MsString started;
} Cold;

typedef struct Watch {
  uint32_t row;
  uint32_t generation;
  uint64_t token;
} Watch;

MS_LIST_DEFINE(WatchList, watch_list, Watch)
MS_LIST_DEFINE(ColdList, cold_list, Cold)
MS_LIST_DEFINE(RowList, row_list, uint32_t)

typedef struct Table {
  WatchList watches;
  _Atomic(Hot *) *hot_chunks;
  size_t hot_len;
  ColdList cold;
  RowList free_rows;
} Table;

typedef struct MsClosure {
  MsObj header;
  void (*code)(struct MsClosure *, int64_t);
} MsClosure;

extern _Thread_local Table promise_table;
extern _Atomic(Hot *) promise_hot_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS];

void promise_fail(const char *text);

static inline MS_ALWAYS_INLINE Hot *promise_hot(size_t row) {
  Hot *const chunk = atomic_load_explicit(&promise_table.hot_chunks[row >> PROMISE_CHUNK_SHIFT], memory_order_relaxed);
  return &chunk[row & PROMISE_CHUNK_MASK];
}

static inline MS_ALWAYS_INLINE uint8_t hot_state(const Hot *h) {
  return atomic_load_explicit(&h->state, memory_order_relaxed);
}
static inline MS_ALWAYS_INLINE void hot_set_state(Hot *h, uint8_t s) {
  atomic_store_explicit(&h->state, s, memory_order_release);
}
static inline MS_ALWAYS_INLINE uint16_t hot_flags(const Hot *h) {
  return atomic_load_explicit(&h->flags, memory_order_relaxed);
}
static inline MS_ALWAYS_INLINE void hot_set_flags(Hot *h, uint16_t f) {
  atomic_store_explicit(&h->flags, f, memory_order_release);
}
static inline MS_ALWAYS_INLINE void hot_or_flags(Hot *h, uint16_t mask) {
  hot_set_flags(h, (uint16_t)(hot_flags(h) | mask));
}
static inline MS_ALWAYS_INLINE void hot_clear_flags(Hot *h, uint16_t mask) {
  hot_set_flags(h, (uint16_t)(hot_flags(h) & ~mask));
}
static inline MS_ALWAYS_INLINE uint32_t hot_gen(const Hot *h) {
  return atomic_load_explicit(&h->generation, memory_order_relaxed);
}
static inline MS_ALWAYS_INLINE void hot_set_gen(Hot *h, uint32_t g) {
  atomic_store_explicit(&h->generation, g, memory_order_release);
}

static inline MS_ALWAYS_INLINE uint64_t promise_own_isolate(void) { return (uint64_t)(ms_sched()->isolate & 0x3fu); }
static inline bool promise_is_foreign(MsPromise id) { return ((uint64_t)id >> ISOLATE_SHIFT) != promise_own_isolate(); }

static inline MS_ALWAYS_INLINE ptrdiff_t promise_row_of(MsPromise id) {
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (promise_is_foreign(id) || low == 0 || low > promise_table.hot_len) return -1;
  const Hot *const hot = promise_hot((size_t)(low - 1));
  if (hot_state(hot) == STATE_FREE || (uint64_t)hot_gen(hot) != (((uint64_t)id >> 32) & GENERATION_MASK)) return -1;
  return (ptrdiff_t)low - 1;
}

static inline MS_ALWAYS_INLINE MsPromise promise_make_id(size_t row) {
  return (MsPromise)(promise_own_isolate() << ISOLATE_SHIFT | (uint64_t)hot_gen(promise_hot(row)) << 32 |
                     (uint64_t)(row + 1));
}

int64_t promise_foreign_outcome(MsPromise id);
MsPromiseProbe promise_foreign_probe(MsPromise id);

static inline size_t promise_new_row(MsPromise id) { return (size_t)((uint64_t)id & 0xffffffffu) - 1; }
void promise_wake(size_t row);
bool promise_claim_queued(size_t row);
bool promise_run_deferred(MsPromise id, int64_t deadline, bool guarded);
ptrdiff_t promise_run_row(MsPromise id, size_t row, int64_t deadline);
bool promise_take_row(size_t row, const MsTypeDesc *desc, uint8_t *out);
void promise_request_cancel(MsPromise id);
uint32_t promise_park_on(MsPromise id, int64_t at_ns);

static inline void promise_release_started(Cold *cold) {
  if ((cold->started.tagged >> MS_STRING_TAG_SHIFT) == MS_STRING_TAG_OWNED) ms_string_release(&cold->started);
  cold->started = ms_string_empty();
}

void promise_release_result(size_t row);
bool promise_row_settled(size_t row);
void promise_free_row(size_t row);

static inline uint8_t *promise_result_bytes(Cold *cold) {
  return cold->small_result ? (uint8_t *)cold->small : cold->result;
}

bool promise_ended_without_value(uint8_t state);
void promise_post_watches(size_t row);
void promise_stop(MsPromise id);
bool promise_run_own(MsPromise id);
bool promise_run_taken(MsPromise id, MsObj *closure);

#endif

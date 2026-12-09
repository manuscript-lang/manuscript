/* promise_table.h: shared table layout and internal prototypes for promise{,_end,_wait}.c. */
#ifndef MS_RUNTIME_CORE_PROMISE_TABLE_H
#define MS_RUNTIME_CORE_PROMISE_TABLE_H

#include "runtime/core/promise.h"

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

typedef struct Hot {
  uint8_t state;
  uint16_t flags;
  uint32_t generation;
  uint64_t token;
} Hot;

enum { PROMISE_SMALL_WORDS = 3 };

typedef struct Cold {
  uint8_t *result;
  uint64_t small[PROMISE_SMALL_WORDS];
  bool small_result;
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
  int32_t fd;
  uint32_t events;
  MsFaultText report;
  int64_t cancel;
  uint64_t queue_sequence;
  uint32_t next_started;
  uint32_t prev_started;
  uint32_t runner;
  MsTaskHandle runner_task;
  MsString started;
} Cold;

typedef struct Watch {
  uint32_t row;
  uint32_t generation;
  uint64_t token;
} Watch;

MS_LIST_DEFINE(WatchList, watch_list, Watch)
MS_LIST_DEFINE(HotList, hot_list, Hot)
MS_LIST_DEFINE(ColdList, cold_list, Cold)
MS_LIST_DEFINE(RowList, row_list, uint32_t)

typedef struct Table {
  WatchList watches;
  HotList hot;
  ColdList cold;
  RowList free_rows;
} Table;

typedef struct MsClosure {
  MsObj header;
  void (*code)(struct MsClosure *, int64_t);
} MsClosure;

extern _Thread_local Table promise_table;

void promise_fail(const char *text);

static inline MS_ALWAYS_INLINE uint64_t promise_own_isolate(void) { return (uint64_t)(ms_sched()->isolate & 0x3fu); }
static inline bool promise_is_foreign(MsPromise id) { return ((uint64_t)id >> ISOLATE_SHIFT) != promise_own_isolate(); }

static inline MS_ALWAYS_INLINE ptrdiff_t promise_row_of(MsPromise id) {
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (promise_is_foreign(id) || low == 0 || low > promise_table.hot.len) {
    return -1;
  }
  const Hot *const hot = &promise_table.hot.ptr[low - 1];
  if (hot->state == STATE_FREE || (uint64_t)hot->generation != (((uint64_t)id >> 32) & GENERATION_MASK)) {
    return -1;
  }
  return (ptrdiff_t)low - 1;
}

static inline MS_ALWAYS_INLINE MsPromise promise_make_id(size_t row) {
  return (MsPromise)(promise_own_isolate() << ISOLATE_SHIFT | (uint64_t)promise_table.hot.ptr[row].generation << 32 |
                     (uint64_t)(row + 1));
}

static inline size_t promise_new_row(MsPromise id) { return (size_t)((uint64_t)id & 0xffffffffu) - 1; }
void promise_wake(size_t row);
bool promise_claim_queued(size_t row);
bool promise_run_deferred(MsPromise id, int64_t deadline, bool guarded);
ptrdiff_t promise_run_row(MsPromise id, size_t row, int64_t deadline);
bool promise_take_row(size_t row, const MsTypeDesc *desc, uint8_t *out);
void promise_request_cancel(MsPromise id);
uint32_t promise_park_on(MsPromise id, int64_t at_ns);
void promise_end_started(uint64_t base);
bool promise_timer_live(uint64_t id, int64_t deadline);
void promise_timer_fire(uint64_t id, int64_t deadline);
bool promise_fd_ready(uint64_t id, uint32_t bits);

static inline void promise_release_started(Cold *cold) {
  if ((cold->started.tagged >> MS_STRING_TAG_SHIFT) == MS_STRING_TAG_OWNED) {
    ms_string_release(&cold->started);
  }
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
void promise_leave_fd(MsPromise id, size_t row);
void promise_stop(MsPromise id);
bool promise_run_own(MsPromise id);
bool promise_run_taken(MsPromise id, MsObj *closure);
bool promise_idle_work(int64_t *wait_ns);
void promise_idle_over(void);
void promise_start_queued(void);
bool promise_work_pending(void);

#endif

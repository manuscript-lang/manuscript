/* promise_table.h: unified MsPromiseCell chunk table and internal prototypes for promise{,_wait}.c and group.c. */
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
  FLAG_REMOTE_WAKE = 1u << 0,
  FLAG_HELD = 1u << 1,
  FLAG_HELD_ERROR = 1u << 2,
  FLAG_DEFERRED = 1u << 3,
  FLAG_TIMED_OUT = 1u << 4,
  FLAG_STOPPED = 1u << 5,
  FLAG_GROUPED = 1u << 6,
  FLAG_QUEUED = 1u << 7,
  FLAG_REMOTE = 1u << 8,
  FLAG_SPREAD = 1u << 9,
  FLAG_LISTENING = 1u << 10,
  FLAG_RUNNING = 1u << 11,
  FLAG_HAS_RESULT = 1u << 12,
  FLAG_GROUP_REMOTE = 1u << 13,
};

enum PromiseMail {
  MAIL_ENDED = 1,
  MAIL_CANCEL,
  MAIL_DROP,
  MAIL_LIMIT,
  MAIL_DROP_CLOSURE,
};

#define GENERATION_MASK 0xffffffu /* 24 bits: `isolate << 56 | generation << 32 | (row + 1)` */
#define ISOLATE_SHIFT 56
#define META_STATE_SHIFT 24
#define META_STATE_MASK 0xfu
#define META_FLAGS_SHIFT 28
#define META_FLAGS_MASK 0xffffu
#define NO_TIME INT64_MAX

enum {
  PROMISE_CHUNK_SHIFT = 9,
  PROMISE_CHUNK_SIZE = 1u << PROMISE_CHUNK_SHIFT,
  PROMISE_CHUNK_MASK = PROMISE_CHUNK_SIZE - 1u,
  PROMISE_CHUNKS = 1024,
  PROMISE_SMALL_WORDS = 3,
};

typedef struct MsPromiseCell {
  _Atomic uint64_t meta; /* gen:24 | state:4 | flags:16 */
  _Atomic uint64_t waiter; /* 0, local MS_WAIT_WORD_TASK | handle, or cross-isolate MsToken */
  _Atomic uint64_t runner_task; /* executing MsTaskHandle on runner_iso, or 0 */
  _Atomic uint32_t runner_iso; /* isolate running runner_task, or MS_NO_ISOLATE */
  _Atomic int64_t limit; /* absolute deadline from msrt_promise_limit, or NO_TIME */
  _Atomic int64_t cancel; /* registered cancel-switch id, or 0 */
  uint64_t small[PROMISE_SMALL_WORDS];
  uint8_t *result;
  const MsTypeDesc *desc;
  MsObj *closure;
  MsTaskHandle creator;
  uint64_t started_at;
  int64_t deadline; /* sleep deadline on owner isolate, or NO_TIME */
  MsFaultText report;
  uint64_t queue_sequence;
  uint32_t next_started;
  uint32_t prev_started;
  uint32_t spread_iso; /* isolate slot reserved by ms_workers_spread_pick while FLAG_SPREAD */
  uint32_t group; /* wait group id while FLAG_GROUPED */
  uint32_t group_tag;
  int64_t cancel_owner; /* cancel-switch id whose intrusive list links this cell while FLAG_LISTENING */
  uint32_t cancel_next; /* cancel-switch listener links while FLAG_LISTENING, 1-based rows */
  uint32_t cancel_prev;
  bool small_result;
  MsString started;
} MsPromiseCell;

MS_LIST_DEFINE(RowList, row_list, uint32_t)

typedef struct Table {
  _Atomic(MsPromiseCell *) *chunks;
  size_t len;
  RowList free_rows;
} Table;

typedef struct MsClosure {
  MsObj header;
  void (*code)(struct MsClosure *, int64_t);
} MsClosure;

extern _Thread_local Table promise_table;
extern _Atomic(MsPromiseCell *) promise_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS];

void promise_fail(const char *text);

static inline MS_ALWAYS_INLINE uint64_t meta_pack(uint32_t gen, uint8_t state, uint16_t flags) {
  return (uint64_t)(gen & GENERATION_MASK) | ((uint64_t)state << META_STATE_SHIFT) |
         ((uint64_t)flags << META_FLAGS_SHIFT);
}
static inline MS_ALWAYS_INLINE uint32_t meta_gen(uint64_t m) { return (uint32_t)(m & GENERATION_MASK); }
static inline MS_ALWAYS_INLINE uint8_t meta_state(uint64_t m) {
  return (uint8_t)((m >> META_STATE_SHIFT) & META_STATE_MASK);
}
static inline MS_ALWAYS_INLINE uint16_t meta_flags(uint64_t m) {
  return (uint16_t)((m >> META_FLAGS_SHIFT) & META_FLAGS_MASK);
}

static inline MS_ALWAYS_INLINE uint64_t cell_meta(const MsPromiseCell *c) {
  return atomic_load_explicit(&c->meta, memory_order_acquire);
}
static inline MS_ALWAYS_INLINE uint64_t cell_meta_relaxed(const MsPromiseCell *c) {
  return atomic_load_explicit(&c->meta, memory_order_relaxed);
}

static inline MS_ALWAYS_INLINE bool cell_update_flags(MsPromiseCell *c, uint32_t gen, uint16_t add, uint16_t clear,
                                                      memory_order order) {
  uint64_t cur = atomic_load_explicit(&c->meta, memory_order_relaxed);
  for (;;) {
    if (meta_gen(cur) != gen || meta_state(cur) == STATE_FREE) return false;
    const uint16_t next_flags = (uint16_t)((meta_flags(cur) | add) & ~clear);
    const uint64_t next = meta_pack(gen, meta_state(cur), next_flags);
    if (next == cur) {
      if (order == memory_order_seq_cst) atomic_thread_fence(memory_order_seq_cst);
      return true;
    }
    if (atomic_compare_exchange_weak_explicit(&c->meta, &cur, next, order, memory_order_relaxed)) return true;
  }
}

static inline MS_ALWAYS_INLINE void cell_or_flags(MsPromiseCell *c, uint16_t mask) {
  const uint32_t gen = meta_gen(cell_meta_relaxed(c));
  (void)cell_update_flags(c, gen, mask, 0, memory_order_acq_rel);
}
static inline MS_ALWAYS_INLINE void cell_clear_flags(MsPromiseCell *c, uint16_t mask) {
  const uint32_t gen = meta_gen(cell_meta_relaxed(c));
  (void)cell_update_flags(c, gen, 0, mask, memory_order_acq_rel);
}

static inline MS_ALWAYS_INLINE bool cell_claim_deferred(MsPromiseCell *c, uint32_t gen, uint16_t add_flags,
                                                        uint16_t clear_extra) {
  uint64_t cur = cell_meta(c);
  for (;;) {
    if (meta_gen(cur) != gen || meta_state(cur) != STATE_PENDING || (meta_flags(cur) & FLAG_DEFERRED) == 0)
      return false;
    const uint16_t next_flags = (uint16_t)((meta_flags(cur) | add_flags) & ~(FLAG_DEFERRED | clear_extra));
    const uint64_t next = meta_pack(gen, STATE_PENDING, next_flags);
    if (atomic_compare_exchange_weak_explicit(&c->meta, &cur, next, memory_order_acq_rel, memory_order_acquire))
      return true;
  }
}

static inline int64_t promise_deadline_after(int64_t ns) {
  const int64_t at = ms_sched_deadline_after(ns > 0 ? ns : 0);
  return at >= NO_TIME ? NO_TIME - 1 : at;
}

static inline MS_ALWAYS_INLINE uint32_t promise_owner_of(MsPromise id) {
  return (uint32_t)((uint64_t)id >> ISOLATE_SHIFT);
}
static inline MS_ALWAYS_INLINE uint32_t promise_id_gen(MsPromise id) {
  return (uint32_t)(((uint64_t)id >> 32) & GENERATION_MASK);
}
static inline MS_ALWAYS_INLINE uint64_t promise_own_isolate(void) { return (uint64_t)(ms_sched()->isolate & 0x3fu); }
static inline bool promise_is_foreign(MsPromise id) { return ((uint64_t)id >> ISOLATE_SHIFT) != promise_own_isolate(); }
static inline size_t promise_new_row(MsPromise id) { return (size_t)((uint64_t)id & 0xffffffffu) - 1; }

static inline MS_ALWAYS_INLINE MsPromiseCell *promise_at(size_t row) {
  MsPromiseCell *const chunk =
      atomic_load_explicit(&promise_table.chunks[row >> PROMISE_CHUNK_SHIFT], memory_order_relaxed);
  return &chunk[row & PROMISE_CHUNK_MASK];
}

static inline MS_ALWAYS_INLINE ptrdiff_t promise_row_of(MsPromise id) {
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (promise_is_foreign(id) || low == 0 || low > promise_table.len) return -1;
  const uint64_t m = cell_meta_relaxed(promise_at((size_t)(low - 1)));
  if (meta_state(m) == STATE_FREE || meta_gen(m) != promise_id_gen(id)) return -1;
  return (ptrdiff_t)low - 1;
}

static inline MS_ALWAYS_INLINE MsPromiseCell *promise_cell_any(MsPromise id, uint64_t *meta_out) {
  const uint32_t iso = promise_owner_of(id);
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (iso >= MS_MAX_ISOLATES || low == 0) return NULL;
  const size_t row = (size_t)(low - 1);
  const size_t chunk_idx = row >> PROMISE_CHUNK_SHIFT;
  if (chunk_idx >= PROMISE_CHUNKS) return NULL;
  MsPromiseCell *const chunk = atomic_load_explicit(&promise_dir[iso][chunk_idx], memory_order_acquire);
  if (chunk == NULL) return NULL;
  MsPromiseCell *const cell = &chunk[row & PROMISE_CHUNK_MASK];
  const uint64_t m = cell_meta(cell);
  if (meta_state(m) == STATE_FREE || meta_gen(m) != promise_id_gen(id)) return NULL;
  *meta_out = m;
  return cell;
}

static inline MS_ALWAYS_INLINE MsPromise promise_make_id(size_t row) {
  return (MsPromise)(promise_own_isolate() << ISOLATE_SHIFT |
                     (uint64_t)meta_gen(cell_meta_relaxed(promise_at(row))) << 32 | (uint64_t)(row + 1));
}

static inline MS_ALWAYS_INLINE bool promise_cell_settled(const MsPromiseCell *cell, uint64_t m) {
  return meta_state(m) != STATE_PENDING &&
         (meta_flags(m) & (FLAG_QUEUED | FLAG_DEFERRED | FLAG_REMOTE | FLAG_RUNNING | FLAG_LISTENING)) == 0 &&
         atomic_load_explicit(&cell->cancel, memory_order_acquire) == 0;
}

static inline uint8_t *promise_result_bytes(MsPromiseCell *cell) {
  return cell->small_result ? (uint8_t *)cell->small : cell->result;
}

static inline void promise_release_started(MsPromiseCell *cell) {
  if ((cell->started.tagged >> MS_STRING_TAG_SHIFT) == MS_STRING_TAG_OWNED) ms_string_release(&cell->started);
  cell->started = ms_string_empty();
}

static inline void promise_post_waiter(uint32_t owner, uint64_t tok) {
  if (tok == 0) return;
  const uint32_t self = ms_sched()->isolate;
  if ((tok & MS_WAIT_WORD_TASK) != 0) {
    if (owner == self) {
      ms_token_post(tok);
      return;
    }
    MsMail *const mail = ms_mail_alloc();
    *mail = (MsMail){.kind = MS_MAIL_TOKEN, .a = tok};
    if (!ms_isolate_post(owner, mail)) ms_mail_free(mail);
    return;
  }
  const uint32_t target = (uint32_t)(tok >> MS_TOKEN_ISOLATE_SHIFT);
  if (target == self)
    ms_token_post(tok);
  else
    ms_token_post_remote(tok);
}

void promise_wake(size_t row);
bool promise_claim_queued(size_t row);
bool promise_run_deferred(MsPromise id, int64_t deadline, bool force_spawn);
ptrdiff_t promise_run_row(MsPromise id, size_t row, int64_t deadline);
bool promise_run_foreign_deferred(MsPromise id, MsPromiseCell *cell, uint64_t m);
bool promise_take_cell(MsPromise id, MsPromiseCell *cell, const MsTypeDesc *desc, uint8_t *out);
void promise_request_cancel(MsPromise id);
void promise_stop(MsPromise id, bool in_mail);
bool promise_desc_may_park(const MsTypeDesc *desc);
void promise_release_result(MsPromiseCell *cell);
void promise_free_row(size_t row);
bool promise_ended_without_value(uint8_t state);
bool promise_run_own(MsPromise id);
bool promise_run_taken(MsPromise id, MsObj *closure);
void promise_drop_deferred_async(MsPromise id, MsObj *closure);
MsGuardStatus promise_drop_closure(MsObj *closure, MsGuardStatus status, MsFaultText *message);

#endif

/* promise.c: per-thread promise table, task/queue/spread startup, completion, and mail handlers. */
#include "runtime/core/promise_table.h"

#include <stdatomic.h>

#include "base/fatal.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"

_Thread_local Table promise_table;
_Atomic(Hot *) promise_hot_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS];
static atomic_bool prm_exit_registered;
static MsPromiseUnread prm_unread_hook;

static void prm_hot_release_all(void) {
  for (size_t iso = 0; iso < MS_MAX_ISOLATES; iso++) {
    for (size_t c = 0; c < PROMISE_CHUNKS; c++) {
      Hot *const chunk = atomic_exchange_explicit(&promise_hot_dir[iso][c], NULL, memory_order_acq_rel);
      ms_free(chunk);
    }
  }
}

int64_t promise_foreign_outcome(MsPromise id) {
  const uint64_t iso = (uint64_t)id >> ISOLATE_SHIFT;
  const uint64_t low = (uint64_t)id & 0xffffffffu;
  if (iso >= MS_MAX_ISOLATES || low == 0) return MS_PROMISE_CLOSED;
  const size_t row = (size_t)(low - 1);
  const size_t chunk_idx = row >> PROMISE_CHUNK_SHIFT;
  if (chunk_idx >= PROMISE_CHUNKS) return MS_PROMISE_CLOSED;
  const Hot *const chunk = atomic_load_explicit(&promise_hot_dir[iso][chunk_idx], memory_order_acquire);
  if (chunk == NULL) return MS_PROMISE_CLOSED;
  const Hot *const h = &chunk[row & PROMISE_CHUNK_MASK];
  const uint32_t want = (uint32_t)(((uint64_t)id >> 32) & GENERATION_MASK);
  const uint32_t g1 = atomic_load_explicit(&h->generation, memory_order_acquire);
  if (g1 != want) return MS_PROMISE_CLOSED;
  const uint8_t st = atomic_load_explicit(&h->state, memory_order_acquire);
  const uint16_t fl = atomic_load_explicit(&h->flags, memory_order_acquire);
  const uint32_t g2 = atomic_load_explicit(&h->generation, memory_order_acquire);
  if (g1 != g2 || st == STATE_FREE) return MS_PROMISE_CLOSED;
  switch (st) {
    case STATE_PENDING: return -1;
    case STATE_OK: return MS_PROMISE_OK;
    case STATE_ERROR: return MS_PROMISE_ERROR;
    case STATE_FAILED: return MS_PROMISE_FAILED;
    case STATE_CANCELLED: return (fl & FLAG_TIMED_OUT) != 0 ? MS_PROMISE_TIMEOUT : MS_PROMISE_CANCELLED;
    case STATE_TAKEN: return MS_PROMISE_CLOSED;
    default: return MS_PROMISE_CLOSED;
  }
}

MsPromiseProbe promise_foreign_probe(MsPromise id) {
  const int64_t out = promise_foreign_outcome(id);
  if (out < 0) return MS_PROMISE_PENDING;
  if (out == MS_PROMISE_CLOSED) return MS_PROMISE_GONE;
  return out == MS_PROMISE_OK ? MS_PROMISE_DONE_PROBE : MS_PROMISE_FAILED_PROBE;
}

void ms_promise_set_unread(MsPromiseUnread unread) { prm_unread_hook = unread; }

/* ---- rows ---- */

static inline MS_ALWAYS_INLINE void prm_keep_started(Cold *cold, const MsString *site) {
  if (site == NULL) return;
  const uint64_t tag = site->tagged >> MS_STRING_TAG_SHIFT;
  cold->started = tag == MS_STRING_TAG_STATIC || tag == MS_STRING_TAG_INLINE ? *site : ms_string_clone(site);
}

static inline MS_ALWAYS_INLINE void prm_reset_row(size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  cold->result = NULL;
  cold->small_result = false;
  cold->desc = NULL;
  cold->closure = NULL;
  cold->task = 0;
  cold->creator = 0;
  cold->deadline = NO_TIME;
  cold->limit = NO_TIME;
  cold->retry = NULL;
  cold->report = (MsFaultText){0};
  cold->cancel = 0;
  cold->started = ms_string_empty();
  Hot *const hot = promise_hot(row);
  hot_set_flags(hot, 0);
  hot->token = 0;
}

static void prm_grow_table(void) {
  if (promise_table.hot_chunks == NULL) {
    promise_table.hot_chunks = promise_hot_dir[promise_own_isolate()];
    if (!atomic_exchange(&prm_exit_registered, true)) ms_release_at_exit(prm_hot_release_all);
  }
  const size_t row = promise_table.hot_len;
  const size_t chunk_idx = row >> PROMISE_CHUNK_SHIFT;
  if (chunk_idx >= PROMISE_CHUNKS) ms_fatal(MS_FATAL_INVARIANT, "too many promises are open at once");
  if (atomic_load_explicit(&promise_table.hot_chunks[chunk_idx], memory_order_relaxed) == NULL) {
    Hot *const fresh = ms_alloc_zeroed(PROMISE_CHUNK_SIZE * sizeof(Hot));
    atomic_store_explicit(&promise_table.hot_chunks[chunk_idx], fresh, memory_order_release);
  }
  promise_table.hot_len = row + 1;
  cold_list_push(&promise_table.cold, (Cold){0});
}

static inline MS_ALWAYS_INLINE MsPromise prm_new_promise(void) {
  size_t row = 0;
  if (promise_table.free_rows.len != 0) {
    row = promise_table.free_rows.ptr[--promise_table.free_rows.len];
  } else {
    row = promise_table.hot_len;
    prm_grow_table();
  }
  Hot *const hot = promise_hot(row);
  uint32_t next_gen = (hot_gen(hot) + 1u) & GENERATION_MASK;
  if (next_gen == 0) next_gen = 1u;
  hot_set_gen(hot, next_gen);
  prm_reset_row(row);
  hot_set_state(hot, STATE_PENDING);
  return promise_make_id(row);
}

MsPromise ms_promise_new(void) { return prm_new_promise(); }

bool promise_ended_without_value(uint8_t state) {
  return state == STATE_ERROR || state == STATE_FAILED || state == STATE_CANCELLED;
}

static inline MS_ALWAYS_INLINE void prm_wake_row(size_t row) {
  Hot *const hot = promise_hot(row);
  const uint8_t st = hot_state(hot);
  if ((hot_flags(hot) & FLAG_GROUPED) != 0 && st != STATE_PENDING) {
    hot_clear_flags(hot, FLAG_GROUPED);
    ms_group_finished(promise_make_id(row), promise_ended_without_value(st));
  }
  const uint64_t token = hot->token;
  hot->token = 0;
  if (token != 0) ms_token_post(token);
  if ((hot_flags(hot) & FLAG_WATCHED) != 0 && st != STATE_PENDING) promise_post_watches(row);
}

void promise_wake(size_t row) { prm_wake_row(row); }

/* ---- completion ---- */

static void prm_drop_block(void *block, const MsTypeDesc *desc, int64_t pipe) {
  if (block == NULL) return;
  if (pipe != 0 && prm_unread_hook != NULL) {
    prm_unread_hook(pipe, block, desc);
    return;
  }
  ms_slot_drop_owned(desc, block);
  ms_free(block);
}

static inline MS_ALWAYS_INLINE void prm_settle(Hot *hot, Cold *cold, size_t row, bool failed) {
  cold->retry = NULL;
  if (cold->closure != NULL || (hot_flags(hot) & FLAG_REMOTE) != 0) {
    hot_or_flags(hot, (uint16_t)(FLAG_HELD | (failed ? FLAG_HELD_ERROR : 0)));
    return;
  }
  hot_set_state(hot, failed ? STATE_ERROR : STATE_OK);
  prm_wake_row(row);
}

static void prm_complete(size_t row, void *block, const MsTypeDesc *desc, bool failed, int64_t pipe) {
  Hot *const hot = promise_hot(row);
  Cold *const cold = &promise_table.cold.ptr[row];
  if (hot_state(hot) != STATE_PENDING || (hot_flags(hot) & FLAG_HELD) != 0) {
    if (block != NULL) prm_drop_block(block, desc, pipe);
    return;
  }
  cold->result = block;
  cold->desc = desc;
  cold->pipe = pipe;
  prm_settle(hot, cold, row, failed);
}

static inline MS_ALWAYS_INLINE void prm_complete_small(size_t row, const uint8_t *value, const MsTypeDesc *desc,
                                                       bool failed) {
  Hot *const hot = promise_hot(row);
  Cold *const cold = &promise_table.cold.ptr[row];
  if (hot_state(hot) != STATE_PENDING || (hot_flags(hot) & FLAG_HELD) != 0) {
    uint64_t copy[PROMISE_SMALL_WORDS];
    __builtin_memcpy(copy, value, desc->size);
    ms_slot_drop_owned(desc, (uint8_t *)copy);
    return;
  }
  ms_copy_slot(cold->small, value, desc->size);
  cold->small_result = true;
  cold->result = NULL;
  cold->desc = desc;
  cold->pipe = 0;
  prm_settle(hot, cold, row, failed);
}

typedef struct PrmWork {
  MsPromise id;
  MsObj *closure;
} PrmWork;

typedef struct PrmTaken {
  MsMail mail;
  PrmWork work;
  uint64_t small[PROMISE_SMALL_WORDS];
  uint8_t *block;
  const MsTypeDesc *desc;
  bool has_result;
  bool small_result;
  bool failed;
} PrmTaken;

static void prm_taken_drop_result(PrmTaken *taken) {
  if (!taken->has_result) return;
  if (taken->small_result) {
    ms_slot_drop_owned(taken->desc, (uint8_t *)taken->small);
  } else if (taken->block != NULL) {
    ms_slot_drop_owned(taken->desc, taken->block);
    ms_free(taken->block);
  }
  taken->has_result = false;
  taken->small_result = false;
  taken->block = NULL;
  taken->desc = NULL;
}

static void prm_send_done(MsPromise id, void *block, const MsTypeDesc *desc, bool failed, int64_t pipe) {
  const uint32_t owner = (uint32_t)((uint64_t)id >> ISOLATE_SHIFT);
  MsMail *const mail = promise_is_foreign(id) ? ms_mail_alloc() : NULL;
  if (mail != NULL) {
    *mail = (MsMail){.kind = MS_MAIL_PROMISE,
                     .a = MAIL_DONE | (failed ? 1u << 16 : 0u),
                     .b = (uint64_t)id,
                     .c = (uint64_t)pipe,
                     .p = block,
                     .q = desc};
    if (ms_isolate_post(owner, mail)) return;
    ms_mail_free(mail);
  }
  prm_drop_block(block, desc, pipe);
}

MS_ALWAYS_INLINE void ms_promise_put(MsPromise id, uint8_t *value, const MsTypeDesc *desc, bool failed) {
  const ptrdiff_t row = promise_row_of(id);
  const size_t size = desc->size;
  if (row >= 0 && size <= sizeof promise_table.cold.ptr[row].small) {
    prm_complete_small((size_t)row, value, desc, failed);
    return;
  }
  if (row < 0) {
    PrmTaken *const taken = ms_task_taken();
    if (taken != NULL && taken->work.id == id) {
      if (taken->has_result) {
        ms_slot_drop_owned(desc, value);
        return;
      }
      taken->has_result = true;
      taken->failed = failed;
      taken->desc = desc;
      if (size <= sizeof taken->small) {
        ms_copy_slot(taken->small, value, size);
        taken->small_result = true;
        taken->block = NULL;
      } else {
        taken->block = ms_alloc(size > 0 ? size : 1);
        __builtin_memcpy(taken->block, value, size);
        taken->small_result = false;
      }
      return;
    }
    uint8_t *const block = ms_alloc(size > 0 ? size : 1);
    __builtin_memcpy(block, value, size);
    prm_send_done(id, block, desc, failed, 0);
    return;
  }
  uint8_t *const block = ms_alloc(size > 0 ? size : 1);
  __builtin_memcpy(block, value, size);
  prm_complete((size_t)row, block, desc, failed, 0);
}

void ms_promise_io_done_block(MsPromise id, void *block, const MsTypeDesc *desc, int64_t pipe) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    prm_send_done(id, block, desc, false, pipe);
    return;
  }
  prm_complete((size_t)row, block, desc, false, pipe);
}

void ms_promise_io_done(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  if (row >= 0)
    prm_complete((size_t)row, NULL, NULL, false, 0);
  else if (promise_is_foreign(id))
    prm_send_done(id, NULL, NULL, false, 0);
}

void ms_promise_io_done_int(MsPromise id, int64_t value) {
  const ptrdiff_t row = promise_row_of(id);
  if (row >= 0) {
    prm_complete_small((size_t)row, (const uint8_t *)&value, &ms_desc_int, false);
    return;
  }
  int64_t *const block = ms_alloc(sizeof value);
  *block = value;
  ms_promise_io_done_block(id, block, &ms_desc_int, 0);
}

void ms_promise_io_done_unit(MsPromise id) { ms_promise_io_done_int(id, 0); }

MS_ALWAYS_INLINE bool promise_take_row(size_t row, const MsTypeDesc *desc, uint8_t *out) {
  Cold *const cold = &promise_table.cold.ptr[row];
  if (promise_result_bytes(cold) == NULL) return false;
  if (cold->small_result) {
    ms_copy_slot(out, cold->small, desc->size);
    cold->small_result = false;
  } else {
    __builtin_memcpy(out, cold->result, desc->size);
    ms_free(cold->result);
    cold->result = NULL;
  }
  cold->desc = NULL;
  hot_set_state(promise_hot(row), STATE_TAKEN);
  if (promise_row_settled(row)) promise_free_row(row);
  return true;
}

bool ms_promise_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) {
  if (promise_is_foreign(id)) return ms_remote_take(id, desc, out);
  const ptrdiff_t row = promise_row_of(id);
  return row >= 0 && promise_take_row((size_t)row, desc, out);
}

void ms_promise_set_remote_wake(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  if (row >= 0) {
    Hot *const hot = promise_hot((size_t)row);
    const bool grouped_now = (hot_flags(hot) & (FLAG_GROUPED | FLAG_REMOTE_WAKE)) == FLAG_GROUPED;
    hot_or_flags(hot, FLAG_REMOTE_WAKE);
    if (grouped_now) ms_group_member_remote(id);
  }
}

void ms_promise_on_drop(MsPromise id, MsPromiseRetry cancel, uintptr_t state) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || hot_state(promise_hot((size_t)row)) != STATE_PENDING) {
    (void)cancel(id, state, MS_WAIT_CANCELLED);
    return;
  }
  promise_table.cold.ptr[row].retry = cancel;
  promise_table.cold.ptr[row].retry_state = state;
}

/* ---- creator started-list links ---- */

static inline MS_ALWAYS_INLINE void prm_link_started(size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  const uint32_t old = ms_task_started_swap(cold->creator, (uint32_t)row + 1);
  cold->next_started = old;
  cold->prev_started = 0;
  if (old != 0) promise_table.cold.ptr[old - 1].prev_started = (uint32_t)row + 1;
}

static inline MS_ALWAYS_INLINE void prm_unlink_started(size_t row, MsTaskHandle creator) {
  Cold *const cold = &promise_table.cold.ptr[row];
  const uint32_t prev = cold->prev_started;
  const uint32_t next = cold->next_started;
  if (prev != 0)
    promise_table.cold.ptr[prev - 1].next_started = next;
  else if (ms_task_started_head(creator) == (uint32_t)row + 1)
    (void)ms_task_started_swap(creator, next);
  if (next != 0) promise_table.cold.ptr[next - 1].prev_started = prev;
  cold->next_started = 0;
  cold->prev_started = 0;
}

/* ---- work execution & startup ---- */

static void prm_run_work(void *argument) {
  const PrmWork *const work = argument;
  MsClosure *const closure = (MsClosure *)(void *)work->closure;
  closure->code(closure, work->id);
}

static void prm_work_ended(MsPromise id, MsGuardStatus status, MsFaultText message) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) {
    ms_fault_text_free(&message);
    return;
  }
  const size_t row = (size_t)found;
  Hot *const hot = promise_hot(row);
  Cold *const cold = &promise_table.cold.ptr[row];
  MsObj *const closure = cold->closure;
  if (status == MS_GUARD_FAULT && !ms_string_is_empty(&cold->started))
    ms_fault_text_add_started(&message, ms_string_span(&cold->started));
  promise_release_started(cold);
  if (closure != NULL) {
    msrt_obj_drop(closure);
    cold->closure = NULL;
  }
  if ((hot_flags(hot) & FLAG_WANT_CANCEL) != 0) {
    hot_clear_flags(hot, FLAG_WANT_CANCEL);
    ms_isolate_want_cancel_add(-1);
  }
  if ((hot_flags(hot) & FLAG_SPREAD) != 0) {
    hot_clear_flags(hot, FLAG_SPREAD);
    ms_workers_spread_release(cold->runner);
  }
  hot_clear_flags(hot, FLAG_REMOTE);
  if (cold->creator != 0) {
    prm_unlink_started(row, cold->creator);
    cold->creator = 0;
  }
  cold->task = 0;
  cold->runner_task = 0;
  const bool interrupted = (hot_flags(hot) & (FLAG_TIMED_OUT | FLAG_STOPPED)) != 0;
  if (hot_state(hot) == STATE_PENDING && (hot_flags(hot) & FLAG_HELD) != 0) {
    const bool error = (hot_flags(hot) & FLAG_HELD_ERROR) != 0;
    if (error && interrupted) promise_release_result(row);
    hot_clear_flags(hot, FLAG_HELD | FLAG_HELD_ERROR);
    hot_set_state(hot, error ? (interrupted ? STATE_CANCELLED : STATE_ERROR) : STATE_OK);
  } else if (hot_state(hot) == STATE_PENDING) {
    uint8_t next_state = STATE_FAILED;
    if (status == MS_GUARD_FAULT) {
      cold->report = message;
      message = (MsFaultText){0};
      next_state = STATE_FAILED;
    } else {
      next_state = status == MS_GUARD_CANCELLED || interrupted ? STATE_CANCELLED : STATE_FAILED;
    }
    if (next_state == STATE_FAILED && cold->report.bytes == NULL) {
      static const char prm_no_result_text[] = "the work ended without a result";
      cold->report.bytes = ms_alloc(sizeof prm_no_result_text - 1);
      __builtin_memcpy(cold->report.bytes, prm_no_result_text, sizeof prm_no_result_text - 1);
      cold->report.length = sizeof prm_no_result_text - 1;
    }
    hot_set_state(hot, next_state);
  }
  ms_fault_text_free(&message);
  promise_wake(row);
}

static void prm_finish_report(size_t row, MsGuardStatus status, MsFaultText *message) {
  if (status != MS_GUARD_FAULT) return;
  Cold *const cold = &promise_table.cold.ptr[row];
  if (!ms_string_is_empty(&cold->started)) {
    ms_fault_text_add_started(message, ms_string_span(&cold->started));
    promise_release_started(cold);
  }
  const uint64_t capture = ms_task_capture();
  if (capture != 0) ms_test_keep_fault(capture, message);
}

static void prm_work_entry(void *argument) {
  const MsPromise id =
      (MsPromise)(uintptr_t)argument;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.cold.ptr[row].closure == NULL) return;
  MsFaultText message = {0};
  PrmWork work = {.id = id, .closure = promise_table.cold.ptr[row].closure};
  const MsGuardStatus status = ms_guard_call(prm_run_work, &work, &message);
  prm_finish_report((size_t)row, status, &message);
  ms_shield_enter();
  prm_work_ended(id, status, message);
  ms_shield_exit();
}

static bool prm_start_task(MsPromise id, MsObj *closure, const MsString *site) {
  const size_t row = promise_new_row(id);
  Cold *const cold = &promise_table.cold.ptr[row];
  cold->closure = closure;
  cold->creator = ms_task_current();
  cold->started_at = ms_started_next();
  prm_keep_started(cold, site);
  prm_link_started(row);
  void *const argument =
      (void *)(uintptr_t)id;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const MsTaskHandle task = ms_task_spawn(prm_work_entry, argument, MS_SPAWN_DETACHED, 0);
  if (task == 0) {
    prm_unlink_started(row, cold->creator);
    cold->closure = NULL;
    cold->creator = 0;
    promise_release_started(cold);
    msrt_obj_drop(closure);
    ms_promise_drop(id);
    promise_fail("cannot start the work: out of stacks");
    return false;
  }
  promise_table.cold.ptr[row].task = task;
  return true;
}

static inline MS_ALWAYS_INLINE bool prm_queue_work(MsPromise id, MsObj *closure, const MsString *site) {
  const size_t row = promise_new_row(id);
  Cold *const cold = &promise_table.cold.ptr[row];
  Hot *const hot = promise_hot(row);
  const bool single = ms_workers_limit() <= 1;
  const bool pushed =
      single ? ms_queue_push_local(ms_sched()->isolate, (uint64_t)id, closure, &cold->queue_sequence)
             : ms_queue_push(ms_sched()->isolate, (uint64_t)id, closure, ms_workers_stress(), &cold->queue_sequence);
  if (!pushed) return false;
  cold->closure = closure;
  cold->creator = ms_task_current();
  cold->started_at = ms_started_next();
  prm_keep_started(cold, site);
  prm_link_started(row);
  hot_or_flags(hot, (uint16_t)(FLAG_DEFERRED | FLAG_QUEUED | (single ? 0 : FLAG_REMOTE_WAKE)));
  if (single)
    ms_sched_note_queued();
  else
    ms_workers_nudge();
  return true;
}

MsPromise ms_promise_start_here(MsObj *closure, const MsString *site) {
  const MsPromise id = ms_promise_new();
  return prm_start_task(id, closure, site) ? id : 0;
}

MS_ALWAYS_INLINE MsPromise ms_promise_start(MsObj *closure, const MsString *site) {
  const MsPromise id = prm_new_promise();
  if (!prm_queue_work(id, closure, site) && !prm_start_task(id, closure, site)) return 0;
  return id;
}

static bool prm_send_work(MsPromise id, MsObj *closure, const MsString *site, uint32_t target) {
  const size_t row = promise_new_row(id);
  Cold *const cold = &promise_table.cold.ptr[row];
  Hot *const hot = promise_hot(row);
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_START, .b = (uint64_t)id, .p = closure};
  if (!ms_isolate_post(target, mail)) {
    ms_mail_free(mail);
    return false;
  }
  cold->closure = NULL;
  cold->creator = ms_task_current();
  cold->started_at = ms_started_next();
  cold->runner = target;
  cold->runner_task = 0;
  prm_keep_started(cold, site);
  prm_link_started(row);
  hot_or_flags(hot, FLAG_REMOTE | FLAG_REMOTE_WAKE | FLAG_SPREAD);
  return true;
}

MsPromise ms_promise_start_spread(MsObj *closure, const MsString *site) {
  const MsPromise id = ms_promise_new();
  const uint32_t target = ms_workers_spread_pick();
  if (target == MS_NO_ISOLATE) return prm_start_task(id, closure, site) ? id : 0;
  if (target == ms_sched()->isolate) {
    if (!prm_start_task(id, closure, site)) {
      ms_workers_spread_release(target);
      return 0;
    }
    const size_t row = promise_new_row(id);
    promise_table.cold.ptr[row].runner = target;
    hot_or_flags(promise_hot(row), FLAG_SPREAD);
    return id;
  }
  if (!prm_send_work(id, closure, site, target)) {
    ms_workers_spread_release(target);
    return prm_start_task(id, closure, site) ? id : 0;
  }
  return id;
}

static inline MS_ALWAYS_INLINE bool prm_claim_row(size_t row, MsPromise id) {
  Hot *const hot = promise_hot(row);
  Cold *const cold = &promise_table.cold.ptr[row];
  const bool single = (hot_flags(hot) & FLAG_REMOTE_WAKE) == 0;
  hot_clear_flags(hot, FLAG_QUEUED);
  const bool ours = single ? ms_queue_remove_local(ms_sched()->isolate, (uint64_t)id, cold->queue_sequence)
                           : ms_queue_remove(ms_sched()->isolate, (uint64_t)id, cold->queue_sequence);
  if (cold->creator != 0 && ours) {
    prm_unlink_started(row, cold->creator);
    cold->creator = 0;
  }
  if (!ours) {
    hot_clear_flags(hot, FLAG_DEFERRED);
    hot_or_flags(hot, FLAG_REMOTE);
    cold->closure = NULL;
    cold->runner_task = 0;
  }
  return ours;
}

bool promise_claim_queued(size_t row) { return prm_claim_row(row, promise_make_id(row)); }

MsPromise ms_promise_defer(MsObj *closure) {
  const MsPromise id = ms_promise_new();
  const size_t row = promise_new_row(id);
  hot_or_flags(promise_hot(row), FLAG_DEFERRED);
  promise_table.cold.ptr[row].closure = closure;
  return id;
}

MsPromise ms_promise_start_idle(MsObj *closure, const MsString *site) {
  return ms_task_count() <= 1 ? ms_promise_defer(closure) : ms_promise_start_here(closure, site);
}

static inline MS_ALWAYS_INLINE ptrdiff_t prm_end_guarded_run(MsPromise id, MsGuardStatus status, MsFaultText message) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || status == MS_GUARD_OK || hot_state(promise_hot((size_t)row)) != STATE_PENDING) {
    ms_fault_text_free(&message);
    return row;
  }
  prm_finish_report((size_t)row, status, &message);
  if (status == MS_GUARD_FAULT) {
    promise_table.cold.ptr[row].report = message;
    hot_set_state(promise_hot((size_t)row), STATE_FAILED);
  } else {
    ms_fault_text_free(&message);
    hot_set_state(promise_hot((size_t)row), STATE_CANCELLED);
  }
  promise_wake((size_t)row);
  return row;
}

static inline MS_ALWAYS_INLINE bool prm_run_row(MsPromise id, size_t row, int64_t deadline, bool guarded,
                                                ptrdiff_t *after) {
  Hot *const hot = promise_hot(row);
  if ((hot_flags(hot) & FLAG_DEFERRED) == 0) return false;
  const bool was_queued = (hot_flags(hot) & FLAG_QUEUED) != 0;
  if ((was_queued && deadline != NO_TIME) || (was_queued && ms_workers_stress())) return false;
  if (was_queued && !prm_claim_row(row, id)) return false;
  guarded = guarded || was_queued;
  hot_clear_flags(hot, FLAG_DEFERRED);
  MsObj *const closure = promise_table.cold.ptr[row].closure;
  promise_table.cold.ptr[row].closure = NULL;
  int64_t until = deadline;
  if (promise_table.cold.ptr[row].limit < until) until = promise_table.cold.ptr[row].limit;
  const int64_t inherited = ms_task_defer_deadline();
  const bool tighter = until < inherited;
  if (tighter) (void)ms_task_set_defer_deadline(until);
  MsFaultText message = {0};
  MsGuardStatus status = MS_GUARD_OK;
  PrmWork work = {.id = id, .closure = closure};
  if (guarded)
    status = ms_guard_call(prm_run_work, &work, &message);
  else
    prm_run_work(&work);
  msrt_obj_drop(closure);
  if (tighter) (void)ms_task_set_defer_deadline(inherited);
  *after = prm_end_guarded_run(id, status, message);
  return true;
}

bool promise_run_deferred(MsPromise id, int64_t deadline, bool guarded) {
  ptrdiff_t row = promise_row_of(id);
  return row >= 0 && prm_run_row(id, (size_t)row, deadline, guarded, &row);
}

MS_ALWAYS_INLINE ptrdiff_t promise_run_row(MsPromise id, size_t row, int64_t deadline) {
  ptrdiff_t after = (ptrdiff_t)row;
  (void)prm_run_row(id, row, deadline, false, &after);
  return after;
}

/* ---- stolen work & isolate mail ---- */

static void prm_send_ended(PrmTaken *taken, MsGuardStatus status, MsFaultText message) {
  taken->mail = (MsMail){.kind = MS_MAIL_PROMISE,
                         .a = MAIL_ENDED | (uint64_t)status << 8,
                         .b = (uint64_t)taken->work.id,
                         .c = message.length,
                         .p = message.bytes};
  MsFaultText detail = {.detail = message.detail};
  ms_fault_text_free(&detail);
  if (!ms_isolate_post((uint32_t)((uint64_t)taken->work.id >> ISOLATE_SHIFT), &taken->mail)) {
    prm_taken_drop_result(taken);
    ms_free(message.bytes);
    ms_free(taken);
  }
}

static void prm_taken_entry(void *argument) {
  PrmTaken *const taken = argument;
  MsMail *const started = ms_mail_alloc();
  *started =
      (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_STARTED, .b = (uint64_t)taken->work.id, .c = ms_task_current()};
  if (!ms_isolate_post_quiet((uint32_t)((uint64_t)taken->work.id >> ISOLATE_SHIFT), started)) ms_mail_free(started);
  ms_task_set_taken(taken);
  MsFaultText message = {0};
  const MsGuardStatus status = ms_guard_call(prm_run_work, &taken->work, &message);
  ms_task_set_taken(NULL);
  if (status == MS_GUARD_FAULT && ms_task_capture() != 0) ms_test_keep_fault(ms_task_capture(), &message);
  ms_shield_enter();
  msrt_obj_drop(taken->work.closure);
  taken->work.closure = NULL;
  prm_send_ended(taken, status, message);
  ms_shield_exit();
}

bool promise_run_taken(MsPromise id, MsObj *closure) {
  PrmTaken *const taken = ms_alloc(sizeof *taken);
  *taken = (PrmTaken){.work = {.id = id, .closure = closure}};
  if (ms_task_spawn(prm_taken_entry, taken, MS_SPAWN_DETACHED, 0) != 0) return true;
  static const char prm_no_stacks_text[] = "cannot start the work: out of stacks";
  MsFaultText message = {.bytes = ms_alloc(sizeof prm_no_stacks_text - 1), .length = sizeof prm_no_stacks_text - 1};
  __builtin_memcpy(message.bytes, prm_no_stacks_text, sizeof prm_no_stacks_text - 1);
  msrt_obj_drop(closure);
  taken->work.closure = NULL;
  prm_send_ended(taken, MS_GUARD_FAULT, message);
  return false;
}

bool promise_run_own(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) return false;
  const size_t row = (size_t)found;
  Cold *const cold = &promise_table.cold.ptr[row];
  hot_clear_flags(promise_hot(row), FLAG_DEFERRED | FLAG_QUEUED);
  void *const argument =
      (void *)(uintptr_t)id;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  cold->task = ms_task_spawn(prm_work_entry, argument, MS_SPAWN_DETACHED, 0);
  return cold->task != 0;
}

void promise_mail(MsMail *mail) {
  const uint64_t op = mail->a & 0xffu;
  const MsPromise id = (MsPromise)mail->b;
  if (op == MS_MAIL_ASK) {
    ms_remote_serve(mail);
    return;
  }
  if (op == MS_MAIL_WATCH) {
    ms_remote_watch(mail);
    return;
  }
  if (op == MS_MAIL_SWITCH) {
    ms_cancel_serve(mail);
    return;
  }
  if (op == MS_MAIL_START) {
    (void)promise_run_taken(id, mail->p);
    ms_mail_free(mail);
    return;
  }
  if (op == MS_MAIL_CANCEL_ID) {
    ms_promise_cancel(id);
    ms_mail_free(mail);
    return;
  }
  if (op != MAIL_CANCEL) {
    const ptrdiff_t queued = promise_row_of(id);
    if (queued >= 0 && (hot_flags(promise_hot((size_t)queued)) & FLAG_QUEUED) != 0)
      (void)promise_claim_queued((size_t)queued);
  }
  if (op == MAIL_CANCEL) {
    ms_task_cancel((MsTaskHandle)mail->b);
  } else if (op == MAIL_DONE) {
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0)
      prm_complete((size_t)row, mail->p, (const MsTypeDesc *)mail->q, (mail->a >> 16 & 1u) != 0, (int64_t)mail->c);
    else
      prm_drop_block(mail->p, (const MsTypeDesc *)mail->q, (int64_t)mail->c);
  } else if (op == MAIL_STARTED) {
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0 && (hot_flags(promise_hot((size_t)row)) & FLAG_REMOTE) != 0) {
      promise_table.cold.ptr[row].runner = mail->from;
      promise_table.cold.ptr[row].runner_task = (MsTaskHandle)mail->c;
      if ((hot_flags(promise_hot((size_t)row)) & FLAG_WANT_CANCEL) != 0) {
        hot_clear_flags(promise_hot((size_t)row), FLAG_WANT_CANCEL);
        ms_isolate_want_cancel_add(-1);
        promise_request_cancel(id);
      }
    }
  } else if (op == MAIL_ENDED) {
    PrmTaken *const taken = (PrmTaken *)(void *)mail;
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0) {
      if (taken->has_result) {
        if (taken->small_result)
          prm_complete_small((size_t)row, (const uint8_t *)taken->small, taken->desc, taken->failed);
        else
          prm_complete((size_t)row, taken->block, taken->desc, taken->failed, 0);
        taken->has_result = false;
        taken->small_result = false;
        taken->block = NULL;
      }
      const MsFaultText message = {.bytes = mail->p, .length = mail->c};
      prm_work_ended(id, (MsGuardStatus)(mail->a >> 8 & 0xffu), message);
    } else {
      prm_taken_drop_result(taken);
      ms_free(mail->p);
    }
    ms_free(mail);
    return;
  }
  ms_mail_free(mail);
}

void promise_discard_mail(MsMail *mail) {
  if (mail->kind != MS_MAIL_PROMISE) return;
  const uint32_t op = (uint32_t)(mail->a & 0xffu);
  if (op == MAIL_DONE && mail->p != NULL) {
    ms_slot_drop_owned((const MsTypeDesc *)mail->q, mail->p);
    ms_free(mail->p);
  } else if (op == MAIL_ENDED) {
    prm_taken_drop_result((PrmTaken *)(void *)mail);
    ms_free(mail->p);
  } else if (op == MS_MAIL_START && mail->p != NULL) {
    msrt_obj_drop((MsObj *)__builtin_assume_aligned(mail->p, _Alignof(MsObj)));
  }
}

/* promise_wait.c: waiting, stopping, ending, teardown, timers, work-stealing, and exported promise ABI. */
#include "runtime/core/promise_table.h"

#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"

/* ---- outcomes & parking ---- */

static int64_t pwait_outcome_meta(uint64_t m) {
  switch (meta_state(m)) {
    case STATE_OK: return MS_PROMISE_OK;
    case STATE_ERROR: return MS_PROMISE_ERROR;
    case STATE_FAILED: return MS_PROMISE_FAILED;
    case STATE_CANCELLED: return (meta_flags(m) & FLAG_TIMED_OUT) != 0 ? MS_PROMISE_TIMEOUT : MS_PROMISE_CANCELLED;
    case STATE_TAKEN: return MS_PROMISE_CLOSED;
    default: return -1;
  }
}

static int64_t pwait_earliest(int64_t a, int64_t b) { return a < b ? a : b; }

static void pwait_disarm_waiter(MsPromiseCell *cell, uint32_t owner, uint64_t my_word, uint64_t earlier) {
  uint64_t expected = my_word;
  const uint64_t restore = earlier == my_word ? 0 : earlier;
  if (!atomic_compare_exchange_strong_explicit(&cell->waiter, &expected, restore, memory_order_acq_rel,
                                               memory_order_relaxed) &&
      restore != 0)
    promise_post_waiter(owner, restore);
}

/* Parks until `id` wakes or `at_ns` expires. When `for_settled` is true, returns immediately if already settled;
 * otherwise returns immediately if no longer STATE_PENDING. */
static uint32_t pwait_park_on(MsPromise id, int64_t at_ns, bool for_settled) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return 0;
  const uint32_t owner = promise_owner_of(id);
  const bool foreign = owner != (uint32_t)promise_own_isolate();
  const uint64_t word = foreign ? ms_token_new(MS_TOKEN_REMOTE) : ms_task_wait_word();
  if (word == 0) return 0;
  const uint64_t earlier = atomic_exchange_explicit(&cell->waiter, word, memory_order_seq_cst);
  const uint64_t check = atomic_load_explicit(&cell->meta, memory_order_seq_cst);
  const bool ready = meta_gen(check) != promise_id_gen(id) || meta_state(check) == STATE_FREE ||
                     (for_settled ? promise_cell_settled(cell, check) : meta_state(check) != STATE_PENDING);
  if (ready) {
    pwait_disarm_waiter(cell, owner, word, earlier);
    if (foreign) ms_token_free(word);
    return 0;
  }
  const uint32_t result =
      foreign ? ms_token_park_at(word, at_ns) : ms_task_park_word(at_ns, (meta_flags(check) & FLAG_REMOTE_WAKE) != 0);
  pwait_disarm_waiter(cell, owner, word, earlier);
  if (foreign) ms_token_free(word);
  return result;
}

/* ---- stopping, ending, and teardown ---- */

static void pwait_set_cancelled_local(MsPromise id, uint16_t clear_flags) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) return;
  MsPromiseCell *const cell = promise_at((size_t)found);
  const uint32_t gen = promise_id_gen(id);
  uint64_t cur = cell_meta(cell);
  while (meta_gen(cur) == gen) {
    const uint8_t next_state = meta_state(cur) == STATE_PENDING ? STATE_CANCELLED : meta_state(cur);
    const uint16_t next_flags = (uint16_t)(meta_flags(cur) & ~clear_flags);
    const uint64_t next = meta_pack(gen, next_state, next_flags);
    if (next == cur) return;
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_seq_cst, memory_order_acquire)) {
      promise_wake((size_t)found);
      return;
    }
  }
}

static bool pwait_drop_closure_local(MsPromise id, MsPromiseCell *cell) {
  if (!cell_claim_deferred(cell, promise_id_gen(id), FLAG_RUNNING, 0)) return false;
  MsObj *const closure = cell->closure;
  cell->closure = NULL;
  if (closure != NULL) {
    MsFaultText drop_msg = {0};
    ms_shield_enter();
    (void)promise_drop_closure(closure, MS_GUARD_CANCELLED, &drop_msg);
    ms_shield_exit();
    ms_fault_text_free(&drop_msg);
  }
  pwait_set_cancelled_local(id, FLAG_RUNNING);
  return true;
}

static void pwait_post_owner_cancel(MsPromise id) {
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_CANCEL_ID, .b = (uint64_t)id};
  if (!ms_isolate_post(promise_owner_of(id), mail)) ms_mail_free(mail);
}

static void pwait_cancel_runner(MsPromiseCell *cell) {
  const MsTaskHandle rt = atomic_load_explicit(&cell->runner_task, memory_order_seq_cst);
  if (rt == 0) return;
  const uint32_t iso = atomic_load_explicit(&cell->runner_iso, memory_order_acquire);
  if (iso == MS_NO_ISOLATE) return;
  if (iso == (uint32_t)promise_own_isolate()) {
    ms_task_cancel(rt);
    return;
  }
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_CANCEL, .b = rt};
  if (!ms_isolate_post(iso, mail)) ms_mail_free(mail);
}

void promise_request_cancel(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return;
  const uint32_t gen = promise_id_gen(id);
  (void)cell_update_flags(cell, gen, FLAG_STOPPED, 0, memory_order_seq_cst);
  if (!promise_is_foreign(id)) {
    const size_t row = promise_new_row(id);
    if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_QUEUED) != 0 && promise_claim_queued(row) &&
        pwait_drop_closure_local(id, cell))
      return;
  }
  pwait_cancel_runner(cell);
}

void promise_stop(MsPromise id, bool in_mail) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL || meta_state(m) != STATE_PENDING) return;
  const uint32_t gen = promise_id_gen(id);
  (void)cell_update_flags(cell, gen, FLAG_STOPPED, 0, memory_order_seq_cst);
  if (promise_is_foreign(id)) {
    pwait_cancel_runner(cell);
    const uint16_t fl = meta_flags(cell_meta(cell));
    if ((fl & (FLAG_QUEUED | FLAG_DEFERRED)) != 0 || (fl & (FLAG_RUNNING | FLAG_REMOTE)) == 0)
      pwait_post_owner_cancel(id);
    return;
  }
  const size_t row = promise_new_row(id);
  if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_QUEUED) != 0) (void)promise_claim_queued(row);
  uint16_t fl = meta_flags(cell_meta(cell));
  if ((fl & (FLAG_RUNNING | FLAG_REMOTE)) != 0) {
    pwait_cancel_runner(cell);
    return;
  }
  if ((fl & FLAG_DEFERRED) != 0) {
    if (in_mail || !ms_sched_can_park()) {
      if (cell_claim_deferred(cell, gen, FLAG_RUNNING, 0)) {
        MsObj *const closure = cell->closure;
        cell->closure = NULL;
        promise_drop_deferred_async(id, closure);
        return;
      }
    } else if (pwait_drop_closure_local(id, cell)) {
      return;
    }
    fl = meta_flags(cell_meta(cell));
    if ((fl & (FLAG_RUNNING | FLAG_REMOTE)) != 0) {
      pwait_cancel_runner(cell);
      return;
    }
  }
  pwait_set_cancelled_local(id, 0);
}

void ms_promise_cancel(MsPromise id) { promise_stop(id, false); }

void msrt_promise_on_cancel(MsPromise id, int64_t cancel) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return;
  const int64_t previous = atomic_exchange_explicit(&cell->cancel, cancel, memory_order_acq_rel);
  if (previous != 0) ms_cancel_unregister(previous, id);
  if (ms_cancel_register(cancel, id)) promise_stop(id, false);
}

void msrt_promise_limit(MsPromise id, int64_t timeout_ns) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return;
  const int64_t at = promise_deadline_after(timeout_ns);
  atomic_store_explicit(&cell->limit, at, memory_order_release);
  if (!promise_is_foreign(id)) {
    ms_sched_arm((uint64_t)id, at);
    return;
  }
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_LIMIT, .b = (uint64_t)id, .c = (uint64_t)at};
  if (!ms_isolate_post(promise_owner_of(id), mail)) ms_mail_free(mail);
}

static bool pwait_has_result_meta(uint64_t m) {
  return meta_state(m) == STATE_OK && (meta_flags(m) & FLAG_HAS_RESULT) != 0;
}

bool ms_promise_end(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return false;
  if (promise_cell_settled(cell, m)) return pwait_has_result_meta(m);
  const int64_t cancel = atomic_exchange_explicit(&cell->cancel, 0, memory_order_acq_rel);
  if (cancel != 0) ms_cancel_unregister(cancel, id);
  if (!promise_is_foreign(id)) {
    const size_t row = promise_new_row(id);
    if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_QUEUED) != 0) (void)promise_claim_queued(row);
    if ((meta_flags(cell_meta(cell)) & FLAG_DEFERRED) != 0) (void)pwait_drop_closure_local(id, cell);
    m = cell_meta(cell);
    if ((meta_flags(m) & (FLAG_RUNNING | FLAG_REMOTE | FLAG_LISTENING)) != 0) {
      if (meta_state(m) == STATE_PENDING) promise_request_cancel(id);
      ms_shield_enter();
      while (promise_cell_any(id, &m) != NULL && (meta_flags(m) & (FLAG_RUNNING | FLAG_REMOTE | FLAG_LISTENING)) != 0)
        (void)pwait_park_on(id, -1, true);
      ms_shield_exit();
    }
  } else {
    promise_stop(id, false);
    ms_shield_enter();
    while (promise_cell_any(id, &m) != NULL && !promise_cell_settled(cell, m)) (void)pwait_park_on(id, -1, true);
    ms_shield_exit();
  }
  return promise_cell_any(id, &m) != NULL && pwait_has_result_meta(m);
}

typedef struct PrmResultDrop {
  const MsTypeDesc *desc;
  uint8_t *heap;
  uint64_t small[PROMISE_SMALL_WORDS];
  bool is_small;
} PrmResultDrop;

bool promise_desc_may_park(const MsTypeDesc *desc) {
  if (desc == NULL) return false;
  switch ((MsKind)desc->kind) {
    case MS_KIND_INT:
    case MS_KIND_FLOAT:
    case MS_KIND_BOOL:
    case MS_KIND_POD:
    case MS_KIND_STRING:
    case MS_KIND_BYTES: return false;
    case MS_KIND_SHARED:
    case MS_KIND_LIST:
    case MS_KIND_MAP:
    case MS_KIND_SET:
    case MS_KIND_CUSTOM: return true;
  }
  return true;
}

static void pwait_drop_result_cb(void *argument) {
  PrmResultDrop *const d = argument;
  ms_slot_drop_owned(d->desc, d->is_small ? (uint8_t *)d->small : d->heap);
}

static void pwait_drop_result_entry(void *argument) {
  PrmResultDrop *const d = argument;
  ms_shield_enter();
  MsFaultText msg = {0};
  (void)ms_guard_call(pwait_drop_result_cb, d, &msg);
  ms_fault_text_free(&msg);
  ms_free(d->heap);
  ms_free(d);
  ms_shield_exit();
}

void promise_release_result(MsPromiseCell *cell) {
  uint8_t *const bytes = promise_result_bytes(cell);
  if (bytes != NULL) {
    if (!ms_sched_can_park() && promise_desc_may_park(cell->desc)) {
      PrmResultDrop *const d = ms_alloc(sizeof *d);
      d->desc = cell->desc;
      d->heap = cell->result;
      d->is_small = cell->small_result;
      if (cell->small_result) __builtin_memcpy(d->small, cell->small, sizeof d->small);
      cell->result = NULL;
      cell->small_result = false;
      cell->desc = NULL;
      if (ms_task_spawn(pwait_drop_result_entry, d, MS_SPAWN_DETACHED, 0) != 0) return;
      MsFaultText msg = {0};
      (void)ms_guard_call(pwait_drop_result_cb, d, &msg);
      ms_fault_text_free(&msg);
      ms_free(d->heap);
      ms_free(d);
      return;
    }
    const MsTypeDesc *const desc = cell->desc;
    uint8_t *const heap = cell->result;
    uint64_t small[PROMISE_SMALL_WORDS];
    const bool is_small = cell->small_result;
    if (is_small) __builtin_memcpy(small, cell->small, sizeof small);
    cell->result = NULL;
    cell->small_result = false;
    cell->desc = NULL;
    ms_slot_drop_owned(desc, is_small ? (uint8_t *)small : heap);
    ms_free(heap);
    return;
  }
  cell->result = NULL;
  cell->small_result = false;
  cell->desc = NULL;
}

MS_ALWAYS_INLINE void promise_free_row(size_t row) {
  MsPromiseCell *const cell = promise_at(row);
  if (cell->result != NULL || cell->small_result) promise_release_result(cell);
  promise_release_started(cell);
  ms_fault_text_free(&cell->report);
  const uint32_t gen = meta_gen(cell_meta_relaxed(cell));
  atomic_store_explicit(&cell->meta, meta_pack(gen, STATE_FREE, 0), memory_order_release);
  if (gen < GENERATION_MASK) row_list_push(&promise_table.free_rows, (uint32_t)row);
}

void ms_promise_drop(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return;
  if (!promise_cell_settled(cell, m)) {
    (void)ms_promise_end(id);
    if (promise_cell_any(id, &m) == NULL) return;
  }
  if (!promise_is_foreign(id)) {
    promise_free_row(promise_new_row(id));
    return;
  }
  /* Claim and drop any untaken result on the caller's own task so mail drain never runs user destructors. */
  const uint32_t gen = promise_id_gen(id);
  uint64_t cur = m;
  while (meta_gen(cur) == gen && (meta_flags(cur) & FLAG_HAS_RESULT) != 0) {
    const uint64_t next = meta_pack(gen, STATE_TAKEN, (uint16_t)(meta_flags(cur) & ~FLAG_HAS_RESULT));
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_acq_rel, memory_order_acquire)) {
      promise_release_result(cell);
      break;
    }
  }
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_DROP, .b = (uint64_t)id};
  if (!ms_isolate_post(promise_owner_of(id), mail)) ms_mail_free(mail);
}

static inline MS_ALWAYS_INLINE bool pwait_close(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL) return false;
  if (!promise_is_foreign(id) && promise_cell_settled(cell, m) && !pwait_has_result_meta(m)) {
    promise_free_row(promise_new_row(id));
    return false;
  }
  if (ms_promise_end(id)) return true;
  ms_promise_drop(id);
  return false;
}

static MsFaultText pwait_fault_report(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL || meta_state(m) != STATE_FAILED || cell->report.bytes == NULL) return (MsFaultText){0};
  return ms_fault_text_clone(&cell->report);
}

static ptrdiff_t pwait_next_to_end(MsTaskHandle me, uint64_t base) {
  for (uint32_t at = ms_task_started_head(me); at != 0; at = promise_at((size_t)(at - 1))->next_started) {
    const MsPromiseCell *const cell = promise_at((size_t)(at - 1));
    const uint16_t flags = meta_flags(cell_meta_relaxed(cell));
    const bool elsewhere = (flags & (FLAG_QUEUED | FLAG_REMOTE)) != 0;
    const MsTaskHandle rt = atomic_load_explicit(&cell->runner_task, memory_order_relaxed);
    if (cell->started_at > base && (elsewhere || ((flags & FLAG_RUNNING) != 0 && rt != 0 && rt != me)))
      return (ptrdiff_t)at - 1;
  }
  return -1;
}

void promise_end_started(uint64_t base) {
  const MsTaskHandle me = ms_task_current();
  ptrdiff_t row = 0;
  while ((row = pwait_next_to_end(me, base)) >= 0) (void)ms_promise_end(promise_make_id((size_t)row));
}

void promise_fail(const char *text) { ms_fault_post_text(MS_FAULT_KIND_FAULT, text); }

static void pwait_drop_queued_work(void *work) {
  msrt_obj_drop((MsObj *)__builtin_assume_aligned(work, _Alignof(MsObj)));
}

void ms_promises_teardown(void) {
  ms_queue_release(ms_sched()->isolate, pwait_drop_queued_work);
  ms_groups_teardown();
  ms_cancel_teardown();
  for (size_t row = 0; row < promise_table.len; row++) {
    MsPromiseCell *const cell = promise_at(row);
    const uint64_t m = cell_meta_relaxed(cell);
    if (meta_state(m) != STATE_FREE) {
      promise_release_result(cell);
      promise_release_started(cell);
      ms_fault_text_free(&cell->report);
      atomic_store_explicit(&cell->meta, meta_pack(meta_gen(m), STATE_FREE, 0), memory_order_release);
    }
  }
  ms_free(promise_table.free_rows.ptr);
  promise_table = (Table){0};
}

/* ---- waiting ---- */

static inline MS_ALWAYS_INLINE int64_t pwait_wait_cell(MsPromise id, int64_t timeout_ns, MsPromiseCell **settled) {
  *settled = NULL;
  uint64_t m = 0;
  MsPromiseCell *cell = promise_cell_any(id, &m);
  if (cell == NULL) return MS_PROMISE_CLOSED;
  const int64_t asked = timeout_ns >= 0 ? promise_deadline_after(timeout_ns) : NO_TIME;
  const int64_t waiter_deadline = pwait_earliest(asked, ms_task_defer_deadline());
  const int64_t lim0 = atomic_load_explicit(&cell->limit, memory_order_acquire);
  int64_t deadline = pwait_earliest(waiter_deadline, lim0);
  const bool foreign = promise_is_foreign(id);
  if (!foreign) {
    const ptrdiff_t after_run = promise_run_row(id, promise_new_row(id), deadline);
    if (after_run < 0) return MS_PROMISE_CLOSED;
  } else if (meta_state(m) == STATE_PENDING && (meta_flags(m) & (FLAG_DEFERRED | FLAG_QUEUED)) == FLAG_DEFERRED) {
    (void)promise_run_foreign_deferred(id, cell, m);
  }
  for (;;) {
    cell = promise_cell_any(id, &m);
    if (cell == NULL) return MS_PROMISE_CLOSED;
    const int64_t code = pwait_outcome_meta(m);
    if (code >= 0) {
      *settled = cell;
      return code;
    }
    const uint32_t woke = pwait_park_on(id, deadline == NO_TIME ? -1 : deadline, false);
    if (woke == MS_WAIT_CANCELLED) {
      (void)ms_promise_end(id);
      return MS_WAITER_CANCELLED;
    }
    cell = promise_cell_any(id, &m);
    if (cell == NULL) return MS_PROMISE_CLOSED;
    if (woke == MS_WAIT_TIMEOUT) {
      const int64_t now = ms_sched_now();
      const int64_t limit = atomic_load_explicit(&cell->limit, memory_order_acquire);
      const bool promise_limit_fired = (limit != NO_TIME && limit <= now) || ((meta_flags(m) & FLAG_TIMED_OUT) != 0);
      const bool waiter_expired = (waiter_deadline != NO_TIME && waiter_deadline <= now) || ms_task_read_limit_passed();
      if (waiter_expired || !promise_limit_fired) {
        if (asked == NO_TIME)
          (void)cell_update_flags(cell, promise_id_gen(id), FLAG_TIMED_OUT, 0, memory_order_seq_cst);
        promise_stop(id, false);
        return MS_PROMISE_TIMEOUT;
      }
      const int64_t done = pwait_outcome_meta(m);
      if (done >= 0) {
        *settled = cell;
        return done;
      }
      if (limit != NO_TIME && limit <= now) {
        if (!foreign) {
          promise_timer_fire((uint64_t)id, limit);
        } else {
          (void)cell_update_flags(cell, promise_id_gen(id), FLAG_TIMED_OUT, 0, memory_order_seq_cst);
          promise_stop(id, false);
        }
      }
      deadline = waiter_deadline;
      continue;
    }
    const int64_t done = pwait_outcome_meta(m);
    if (done >= 0) {
      *settled = cell;
      return done;
    }
  }
}

int64_t ms_promise_wait(MsPromise id, int64_t timeout_ns) {
  MsPromiseCell *settled = NULL;
  return pwait_wait_cell(id, timeout_ns, &settled);
}

static inline MS_ALWAYS_INLINE int64_t pwait_result(MsPromise id, const MsTypeDesc *desc, uint8_t *out, bool *taken) {
  MsPromiseCell *settled = NULL;
  const int64_t code = pwait_wait_cell(id, -1, &settled);
  *taken = false;
  if (code == MS_PROMISE_OK && settled != NULL) *taken = promise_take_cell(id, settled, desc, out);
  return code;
}

bool ms_promise_done(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL || meta_state(m) != STATE_PENDING) return true;
  const bool foreign = promise_is_foreign(id);
  const bool active =
      foreign || (meta_flags(m) & (FLAG_QUEUED | FLAG_REMOTE | FLAG_RUNNING)) != 0 || cell->closure != NULL;
  if (active) ms_task_yield();
  return promise_cell_any(id, &m) == NULL || meta_state(m) != STATE_PENDING;
}

MsPromiseProbe ms_promise_probe(MsPromise id) {
  uint64_t m = 0;
  if (promise_cell_any(id, &m) == NULL) return MS_PROMISE_GONE;
  const uint8_t st = meta_state(m);
  if (st == STATE_PENDING) return MS_PROMISE_PENDING;
  if (st == STATE_TAKEN) return MS_PROMISE_GONE;
  return promise_ended_without_value(st) ? MS_PROMISE_FAILED_PROBE : MS_PROMISE_DONE_PROBE;
}

bool ms_promise_completes_elsewhere(MsPromise id) {
  if (promise_is_foreign(id)) return true;
  uint64_t m = 0;
  if (promise_cell_any(id, &m) == NULL) return false;
  return meta_state(m) == STATE_PENDING && (meta_flags(m) & FLAG_REMOTE_WAKE) != 0;
}

bool ms_promise_run_inline(MsPromise id) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL || meta_state(m) != STATE_PENDING || (meta_flags(m) & FLAG_DEFERRED) == 0) return false;
  if (promise_is_foreign(id)) return promise_run_foreign_deferred(id, cell, m);
  return promise_run_deferred(id, NO_TIME, false);
}

/* ---- waiting for any ---- */

static ptrdiff_t pwait_first_done(const MsPromise *ids, size_t count) {
  for (size_t at = 0; at < count; at++) {
    uint64_t m = 0;
    if (promise_cell_any(ids[at], &m) == NULL || meta_state(m) != STATE_PENDING) return (ptrdiff_t)at;
  }
  return -1;
}

static bool pwait_set_tokens(const MsPromise *ids, size_t count, uint64_t from, uint64_t to) {
  for (size_t at = 0; at < count; at++) {
    uint64_t m = 0;
    MsPromiseCell *const cell = promise_cell_any(ids[at], &m);
    if (cell == NULL) continue;
    if (to != 0) {
      uint64_t expected = 0;
      if (!atomic_compare_exchange_strong_explicit(&cell->waiter, &expected, to, memory_order_seq_cst,
                                                   memory_order_relaxed)) {
        (void)pwait_set_tokens(ids, at, to, 0);
        promise_fail("another task is already waiting on this promise");
        return false;
      }
    } else {
      uint64_t expected = from;
      (void)atomic_compare_exchange_strong_explicit(&cell->waiter, &expected, 0, memory_order_acq_rel,
                                                    memory_order_relaxed);
    }
  }
  return true;
}

static bool pwait_is_queued(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  return row >= 0 && (meta_flags(cell_meta_relaxed(promise_at((size_t)row))) & FLAG_QUEUED) != 0;
}

static bool pwait_any_foreign(const MsPromise *ids, size_t count) {
  for (size_t at = 0; at < count; at++)
    if (promise_is_foreign(ids[at])) return true;
  return false;
}

int64_t ms_promise_wait_any(const MsPromise *ids, size_t count, int64_t timeout_ns) {
  const bool mixed = pwait_any_foreign(ids, count);
  const bool racing = count > 1;
  int64_t deadline = timeout_ns >= 0 ? promise_deadline_after(timeout_ns) : NO_TIME;
  deadline = pwait_earliest(deadline, ms_task_defer_deadline());
  ptrdiff_t done = pwait_first_done(ids, count);
  if (done < 0) {
    for (size_t at = 0; at < count && done < 0; at++) {
      const bool ran = mixed ? (promise_is_foreign(ids[at]) ? ms_promise_run_inline(ids[at])
                                                            : promise_run_deferred(ids[at], deadline, racing))
                             : (!pwait_is_queued(ids[at]) && promise_run_deferred(ids[at], deadline, racing));
      if (ran) done = pwait_first_done(ids, count);
    }
    if (done < 0) done = pwait_first_done(ids, count);
  }
  for (;;) {
    if (done >= 0) return done;
    bool elsewhere = mixed;
    for (size_t at = 0; !elsewhere && at < count; at++) elsewhere = ms_promise_completes_elsewhere(ids[at]);
    const uint64_t token = ms_token_new(elsewhere ? MS_TOKEN_REMOTE : 0);
    if (token == 0) {
      promise_fail("out of wait tokens");
      return 0;
    }
    if (!pwait_set_tokens(ids, count, 0, token)) {
      ms_token_free(token);
      return 0;
    }
    done = pwait_first_done(ids, count);
    if (done >= 0) {
      (void)pwait_set_tokens(ids, count, token, 0);
      ms_token_free(token);
      return done;
    }
    const uint32_t result = ms_token_park_at(token, deadline == NO_TIME ? -1 : deadline);
    (void)pwait_set_tokens(ids, count, token, 0);
    ms_token_free(token);
    if (result == MS_WAIT_CANCELLED) return MS_WAITER_CANCELLED;
    if (result == MS_WAIT_TIMEOUT) return -1;
    done = pwait_first_done(ids, count);
  }
}

/* ---- sleeps & limits ---- */

MsPromise msrt_promise_sleep(int64_t ns) {
  const MsPromise id = ms_promise_new();
  const size_t row = promise_new_row(id);
  const int64_t at = promise_deadline_after(ns);
  promise_at(row)->deadline = at;
  ms_sched_arm((uint64_t)id, at);
  return id;
}

bool promise_timer_live(uint64_t id, int64_t deadline) {
  const ptrdiff_t row = promise_row_of((MsPromise)id);
  if (row < 0) return false;
  const MsPromiseCell *const cell = promise_at((size_t)row);
  return meta_state(cell_meta_relaxed(cell)) == STATE_PENDING &&
         (cell->deadline == deadline || atomic_load_explicit(&cell->limit, memory_order_relaxed) == deadline);
}

void promise_timer_fire(uint64_t id, int64_t deadline) {
  const MsPromise promise = (MsPromise)id;
  ptrdiff_t row = promise_row_of(promise);
  if (row >= 0 && atomic_load_explicit(&promise_at((size_t)row)->limit, memory_order_relaxed) == deadline) {
    MsPromiseCell *const cell = promise_at((size_t)row);
    (void)cell_update_flags(cell, promise_id_gen(promise), FLAG_TIMED_OUT, 0, memory_order_seq_cst);
    atomic_store_explicit(&cell->limit, NO_TIME, memory_order_relaxed);
    promise_stop(promise, true);
    row = promise_row_of(promise);
  }
  if (row >= 0) {
    MsPromiseCell *const cell = promise_at((size_t)row);
    if (meta_state(cell_meta_relaxed(cell)) == STATE_PENDING && cell->deadline == deadline) {
      cell->deadline = NO_TIME;
      int64_t zero = 0;
      ms_promise_put(promise, (uint8_t *)&zero, &ms_desc_int, false);
    }
  }
}

/* ---- idle work stealing ---- */

typedef struct PwaitLook {
  bool on;
  uint32_t empty;
  int64_t rest_ns;
} PwaitLook;
static _Thread_local PwaitLook pwait_look;
static _Thread_local uint32_t pwait_victim_cursor;

static void pwait_look_start(void) {
  if (!pwait_look.on) {
    pwait_look = (PwaitLook){.on = true, .rest_ns = MS_WORKER_BEAT_NS};
    ms_isolate_look_begin();
  }
}

static void pwait_look_stop(void) {
  if (pwait_look.on) {
    pwait_look.on = false;
    ms_isolate_look_end();
  }
}

static uint32_t pwait_scan_bound(uint32_t self) {
  uint32_t bound = ms_isolate_bound();
  if (self < MS_MAX_ISOLATES && bound <= self) bound = self + 1;
  return bound;
}

static bool pwait_queues_hold_work(uint32_t self) {
  const uint32_t bound = pwait_scan_bound(self);
  for (uint32_t other = 0; other < bound; other++)
    if ((other == self || ms_isolate_live(other)) && ms_queue_length(other) != 0) return true;
  return false;
}

bool promise_idle_work(int64_t *wait_ns) {
  const uint32_t self = ms_sched()->isolate;
  *wait_ns = -1;
  const size_t own_len = ms_queue_length(self);
  if (ms_workers_limit() <= 1 && own_len == 0) return false;
  const int64_t now = ms_sched_now();
  int64_t wait = -1;
  if (own_len != 0 && ms_workers_own_beat(own_len) == 0) {
    uint64_t id = 0;
    void *work = NULL;
    int64_t oldest = INT64_MAX;
    if (ms_queue_steal(self, now, 0, &id, &work, &oldest)) {
      if (promise_run_own((MsPromise)id)) {
        pwait_look_stop();
        if (pwait_queues_hold_work(self)) ms_workers_nudge_next();
        return true;
      }
    } else if (oldest != INT64_MAX) {
      const int64_t left = oldest - now;
      wait = wait < 0 || left < wait ? left : wait;
    }
  }
  const uint32_t bound = pwait_scan_bound(self);
  const uint32_t start = bound > 0 ? pwait_victim_cursor++ % bound : 0;
  for (uint32_t step = 0; step < bound; step++) {
    const uint32_t other = (start + step) % bound;
    const bool own = other == self;
    const size_t len = ms_queue_length(other);
    if ((!own && !ms_isolate_live(other)) || len == 0) continue;
    const int64_t beat = own ? ms_workers_own_beat(len) : MS_WORKER_BEAT_NS;
    uint64_t id = 0;
    void *work = NULL;
    int64_t oldest = INT64_MAX;
    if (ms_queue_steal(other, now, beat, &id, &work, &oldest)) {
      if (own ? promise_run_own((MsPromise)id) : promise_run_taken((MsPromise)id, work)) {
        pwait_look_stop();
        const size_t rem = ms_queue_length(other);
        if (rem > 0 || pwait_queues_hold_work(self)) {
          ms_workers_nudge_next();
          if (rem > 1) ms_workers_nudge_next();
        }
        return true;
      }
      continue;
    }
    if (oldest != INT64_MAX) {
      const int64_t left = oldest + beat - now;
      wait = wait < 0 || left < wait ? left : wait;
    }
  }
  const bool nudged = ms_isolate_take_nudge();
  if (wait < 0) {
    if (nudged) pwait_look_start();
    if (!pwait_look.on) return false;
    pwait_look.empty++;
    if (pwait_look.empty > MS_WORKER_EMPTY_LOOKS) {
      pwait_look_stop();
      if (!pwait_queues_hold_work(self)) return false;
      pwait_look_start();
    }
    wait = pwait_look.rest_ns;
    pwait_look.rest_ns =
        pwait_look.rest_ns * 2 < MS_WORKER_LOOK_MAX_NS ? pwait_look.rest_ns * 2 : MS_WORKER_LOOK_MAX_NS;
  } else {
    pwait_look_start();
    pwait_look.empty = 0;
    pwait_look.rest_ns = MS_WORKER_BEAT_NS;
  }
  *wait_ns = wait > 0 ? wait : 0;
  return false;
}

void promise_idle_over(void) { pwait_look_stop(); }

void promise_start_queued(void) {
  if (ms_workers_limit() > 1) return;
  const uint32_t self = ms_sched()->isolate;
  uint64_t id = 0;
  void *work = NULL;
  while (ms_queue_steal(self, 0, -1, &id, &work, NULL)) (void)promise_run_own((MsPromise)id);
}

bool promise_work_pending(void) {
  const uint32_t self = ms_sched()->isolate;
  if (ms_workers_limit() <= 1) {
    const size_t len = ms_queue_length(self);
    return len != 0 && ms_queue_due(self, ms_sched_now(), ms_workers_own_beat(len));
  }
  const uint32_t bound = pwait_scan_bound(self);
  int64_t now = 0;
  for (uint32_t other = 0; other < bound; other++) {
    const bool own = other == self;
    const size_t len = ms_queue_length(other);
    if ((!own && !ms_isolate_live(other)) || len == 0) continue;
    if (now == 0) now = ms_sched_now();
    if (ms_queue_due(other, now, own ? ms_workers_own_beat(len) : MS_WORKER_BEAT_NS)) return true;
  }
  return false;
}

/* ---- exported promise/group/cancel ABI ---- */

static int64_t pabi_end_wait(int64_t answer) {
  if (answer != MS_WAITER_CANCELLED) return answer;
  ms_cancel_deliver();
  return -1;
}

int64_t msrt_group_next(int64_t group) { return pabi_end_wait(ms_group_next(group)); }

int64_t msrt_group_join(int64_t group, const MsList *ids, int64_t from) {
  return ms_group_join(group, (const MsPromise *)(const void *)ids->ptr, ids->len, (size_t)from);
}

void msrt_promise_cancel(int64_t id) { ms_promise_cancel(id); }
int64_t msrt_promise_defer(MsObj *work) { return ms_promise_defer(work); }
uint8_t msrt_promise_done(int64_t id) { return ms_promise_done(id) ? 1 : 0; }
void msrt_promise_drop(int64_t id) { ms_promise_drop(id); }
uint8_t msrt_promise_close(int64_t id) { return pwait_close(id) ? 1 : 0; }

void msrt_promise_fault_report(int64_t id, MsString *out) {
  MsFaultText report = pwait_fault_report(id);
  *out = ms_string_from_span(ms_span_of(report.bytes, report.length));
  ms_fault_text_free(&report);
}

void msrt_promise_put(int64_t id, uint8_t *value, const MsTypeDesc *d, int64_t failed) {
  ms_promise_put(id, value, d, failed != 0);
}

int64_t msrt_promise_run_watched(int64_t id, int64_t group, const MsList *ids, int64_t from) {
  return ms_promise_run_watched(id, group, (const MsPromise *)(const void *)ids->ptr, ids->len, (size_t)from);
}

int64_t msrt_promise_spawn(MsObj *work, const MsString *site, int64_t how) {
  switch (how) {
    case 1: return ms_promise_start_spread(work, site);
    case 2: return ms_promise_start_here(work, site);
    case 3: return ms_promise_start_idle(work, site);
    default: return ms_promise_start(work, site);
  }
}
uint8_t msrt_promise_take(int64_t id, const MsTypeDesc *d, uint8_t *out) { return ms_promise_take(id, d, out) ? 1 : 0; }
int64_t msrt_promise_wait(int64_t id, int64_t timeout_ns) { return pabi_end_wait(ms_promise_wait(id, timeout_ns)); }

uint8_t msrt_promise_result(int64_t id, const MsTypeDesc *d, uint8_t *out) {
  bool taken = false;
  (void)pabi_end_wait(pwait_result(id, d, out, &taken));
  return taken ? 1 : 0;
}

int64_t msrt_promise_wait_any(const MsList *ids, int64_t timeout_ns) {
  return pabi_end_wait(ms_promise_wait_any((const MsPromise *)(const void *)ids->ptr, ids->len, timeout_ns));
}

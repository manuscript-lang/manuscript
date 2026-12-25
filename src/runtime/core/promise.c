/* promise.c: unified per-isolate promise cell table, task/queue/spread startup, completion, and mail handlers. */
#include "runtime/core/promise_table.h"

#include <stdatomic.h>

#include "base/fatal.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"

_Thread_local Table promise_table;
_Atomic(MsPromiseCell *) promise_dir[MS_MAX_ISOLATES][PROMISE_CHUNKS];
static atomic_bool prm_exit_registered;

static void prm_dir_release_all(void) {
  for (size_t iso = 0; iso < MS_MAX_ISOLATES; iso++) {
    for (size_t c = 0; c < PROMISE_CHUNKS; c++) {
      MsPromiseCell *const chunk = atomic_exchange_explicit(&promise_dir[iso][c], NULL, memory_order_acq_rel);
      ms_free(chunk);
    }
  }
}

/* ---- cells ---- */

static inline MS_ALWAYS_INLINE void prm_keep_started(MsPromiseCell *cell, const MsString *site) {
  if (site == NULL) return;
  const uint64_t tag = site->tagged >> MS_STRING_TAG_SHIFT;
  cell->started = tag == MS_STRING_TAG_STATIC || tag == MS_STRING_TAG_INLINE ? *site : ms_string_clone(site);
}

static inline MS_ALWAYS_INLINE void prm_reset_cell(MsPromiseCell *cell) {
  atomic_store_explicit(&cell->waiter, 0, memory_order_relaxed);
  atomic_store_explicit(&cell->runner_task, 0, memory_order_relaxed);
  atomic_store_explicit(&cell->runner_iso, MS_NO_ISOLATE, memory_order_relaxed);
  atomic_store_explicit(&cell->limit, NO_TIME, memory_order_relaxed);
  atomic_store_explicit(&cell->cancel, 0, memory_order_relaxed);
  cell->result = NULL;
  cell->small_result = false;
  cell->desc = NULL;
  cell->closure = NULL;
  cell->creator = 0;
  cell->deadline = NO_TIME;
  cell->report = (MsFaultText){0};
  cell->started = ms_string_empty();
}

static void prm_grow_table(void) {
  if (promise_table.chunks == NULL) {
    promise_table.chunks = promise_dir[promise_own_isolate()];
    if (!atomic_exchange(&prm_exit_registered, true)) ms_release_at_exit(prm_dir_release_all);
  }
  const size_t row = promise_table.len;
  const size_t chunk_idx = row >> PROMISE_CHUNK_SHIFT;
  if (chunk_idx >= PROMISE_CHUNKS) ms_fatal(MS_FATAL_INVARIANT, "too many promises are open at once");
  if (atomic_load_explicit(&promise_table.chunks[chunk_idx], memory_order_relaxed) == NULL) {
    MsPromiseCell *const fresh = ms_alloc_zeroed(PROMISE_CHUNK_SIZE * sizeof(MsPromiseCell));
    atomic_store_explicit(&promise_table.chunks[chunk_idx], fresh, memory_order_release);
  }
  promise_table.len = row + 1;
}

static inline MS_ALWAYS_INLINE MsPromise prm_new_promise(void) {
  size_t row = 0;
  if (promise_table.free_rows.len != 0) {
    row = promise_table.free_rows.ptr[--promise_table.free_rows.len];
  } else {
    row = promise_table.len;
    prm_grow_table();
  }
  MsPromiseCell *const cell = promise_at(row);
  uint32_t next_gen = (meta_gen(cell_meta_relaxed(cell)) + 1u) & GENERATION_MASK;
  if (next_gen == 0) next_gen = 1u;
  prm_reset_cell(cell);
  atomic_store_explicit(&cell->meta, meta_pack(next_gen, STATE_PENDING, 0), memory_order_release);
  return (MsPromise)(promise_own_isolate() << ISOLATE_SHIFT | (uint64_t)next_gen << 32 | (uint64_t)(row + 1));
}

MsPromise ms_promise_new(void) { return prm_new_promise(); }

bool promise_ended_without_value(uint8_t state) {
  return state == STATE_ERROR || state == STATE_FAILED || state == STATE_CANCELLED;
}

static inline MS_ALWAYS_INLINE void prm_set_state(MsPromiseCell *cell, uint32_t gen, uint8_t state, uint16_t add,
                                                  uint16_t clear) {
  uint64_t cur = atomic_load_explicit(&cell->meta, memory_order_relaxed);
  for (;;) {
    if (meta_gen(cur) != gen || meta_state(cur) == STATE_FREE) return;
    const uint16_t next_flags = (uint16_t)((meta_flags(cur) | add) & ~clear);
    const uint64_t next = meta_pack(gen, state, next_flags);
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_seq_cst, memory_order_relaxed))
      return;
  }
}

static inline MS_ALWAYS_INLINE void prm_wake_row(size_t row) {
  MsPromiseCell *const cell = promise_at(row);
  const uint64_t m = cell_meta(cell);
  const uint8_t st = meta_state(m);
  if ((meta_flags(m) & FLAG_GROUPED) != 0 && st != STATE_PENDING) {
    cell_clear_flags(cell, FLAG_GROUPED);
    ms_group_finished(promise_make_id(row), promise_ended_without_value(st));
  }
  const uint64_t tok = atomic_exchange_explicit(&cell->waiter, 0, memory_order_seq_cst);
  if (tok != 0) promise_post_waiter((uint32_t)promise_own_isolate(), tok);
}

void promise_wake(size_t row) { prm_wake_row(row); }

/* ---- completion & taking ---- */

MS_ALWAYS_INLINE void ms_promise_put(MsPromise id, uint8_t *value, const MsTypeDesc *desc, bool failed) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell == NULL || meta_state(m) != STATE_PENDING || (meta_flags(m) & FLAG_HELD) != 0) {
    ms_slot_drop_owned(desc, value);
    return;
  }
  const size_t size = desc->size;
  if (size <= sizeof cell->small) {
    ms_copy_slot(cell->small, value, size);
    cell->small_result = true;
    cell->result = NULL;
  } else {
    uint8_t *const block = ms_alloc(size > 0 ? size : 1);
    __builtin_memcpy(block, value, size);
    cell->result = block;
    cell->small_result = false;
  }
  cell->desc = desc;
  const uint32_t gen = promise_id_gen(id);
  const uint16_t flags = meta_flags(m);
  if (promise_is_foreign(id) || (flags & (FLAG_RUNNING | FLAG_REMOTE)) != 0 || cell->closure != NULL) {
    const uint16_t add = (uint16_t)(FLAG_HELD | FLAG_HAS_RESULT | (failed ? FLAG_HELD_ERROR : 0));
    (void)cell_update_flags(cell, gen, add, 0, memory_order_release);
    return;
  }
  prm_set_state(cell, gen, failed ? STATE_ERROR : STATE_OK, FLAG_HAS_RESULT, 0);
  prm_wake_row(promise_new_row(id));
}

MS_ALWAYS_INLINE bool promise_take_cell(MsPromise id, MsPromiseCell *cell, const MsTypeDesc *desc, uint8_t *out) {
  const uint32_t gen = promise_id_gen(id);
  uint64_t cur = cell_meta(cell);
  for (;;) {
    const uint8_t st = meta_state(cur);
    if (meta_gen(cur) != gen || (st != STATE_OK && st != STATE_ERROR) || (meta_flags(cur) & FLAG_HAS_RESULT) == 0)
      return false;
    const uint64_t next = meta_pack(gen, STATE_TAKEN, (uint16_t)(meta_flags(cur) & ~FLAG_HAS_RESULT));
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_acq_rel, memory_order_acquire))
      break;
  }
  if (cell->small_result) {
    ms_copy_slot(out, cell->small, desc->size);
    cell->small_result = false;
  } else if (cell->result != NULL) {
    __builtin_memcpy(out, cell->result, desc->size);
    ms_free(cell->result);
    cell->result = NULL;
  }
  cell->desc = NULL;
  if (!promise_is_foreign(id)) {
    const size_t row = promise_new_row(id);
    if (promise_cell_settled(cell, cell_meta_relaxed(cell))) promise_free_row(row);
  } else {
    MsMail *const mail = ms_mail_alloc();
    *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_DROP, .b = (uint64_t)id};
    if (!ms_isolate_post(promise_owner_of(id), mail)) ms_mail_free(mail);
  }
  return true;
}

bool ms_promise_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) {
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  return cell != NULL && promise_take_cell(id, cell, desc, out);
}

/* ---- creator started-list links ---- */

static inline MS_ALWAYS_INLINE void prm_link_started(size_t row) {
  MsPromiseCell *const cell = promise_at(row);
  const uint32_t old = ms_task_started_swap(cell->creator, (uint32_t)row + 1);
  cell->next_started = old;
  cell->prev_started = 0;
  if (old != 0) promise_at((size_t)(old - 1))->prev_started = (uint32_t)row + 1;
}

static inline MS_ALWAYS_INLINE void prm_unlink_started(size_t row, MsTaskHandle creator) {
  MsPromiseCell *const cell = promise_at(row);
  const uint32_t prev = cell->prev_started;
  const uint32_t next = cell->next_started;
  if (prev != 0)
    promise_at((size_t)(prev - 1))->next_started = next;
  else if (ms_task_started_head(creator) == (uint32_t)row + 1)
    (void)ms_task_started_swap(creator, next);
  if (next != 0) promise_at((size_t)(next - 1))->prev_started = prev;
  cell->next_started = 0;
  cell->prev_started = 0;
}

/* ---- work execution & startup ---- */

typedef struct PrmWork {
  MsPromise id;
  MsObj *closure;
} PrmWork;

static void prm_run_work(void *argument) {
  const PrmWork *const work = argument;
  MsClosure *const closure = (MsClosure *)(void *)work->closure;
  closure->code(closure, work->id);
}

static inline void prm_publish_runner(MsPromiseCell *cell, uint32_t gen, MsTaskHandle task) {
  atomic_store_explicit(&cell->runner_iso, ms_sched()->isolate, memory_order_relaxed);
  atomic_store_explicit(&cell->runner_task, task, memory_order_seq_cst);
  const uint64_t m = atomic_load_explicit(&cell->meta, memory_order_seq_cst);
  if (meta_gen(m) == gen && (meta_flags(m) & (FLAG_STOPPED | FLAG_TIMED_OUT)) != 0) ms_task_cancel(task);
}

static void prm_drop_obj(void *argument) { msrt_obj_drop((MsObj *)argument); }

MsGuardStatus promise_drop_closure(MsObj *closure, MsGuardStatus status, MsFaultText *message) {
  if (closure == NULL) return status;
  MsFaultText drop_msg = {0};
  const MsGuardStatus dstatus = ms_guard_call(prm_drop_obj, closure, &drop_msg);
  if (dstatus == MS_GUARD_FAULT) {
    if (status != MS_GUARD_FAULT) {
      ms_fault_text_free(message);
      *message = drop_msg;
      return MS_GUARD_FAULT;
    }
    ms_fault_text_free(&drop_msg);
  }
  return status;
}

static void prm_release_result_cb(void *argument) { promise_release_result((MsPromiseCell *)argument); }

static void prm_release_result_guarded(MsPromiseCell *cell) {
  MsFaultText drop_msg = {0};
  (void)ms_guard_call(prm_release_result_cb, cell, &drop_msg);
  ms_fault_text_free(&drop_msg);
}

typedef struct PrmEndedWork {
  MsPromise id;
  MsGuardStatus status;
  MsFaultText message;
} PrmEndedWork;

static void prm_work_ended(MsPromise id, MsGuardStatus status, MsFaultText message);

static void prm_ended_async_entry(void *argument) {
  PrmEndedWork *const w = argument;
  const MsPromise id = w->id;
  const MsGuardStatus status = w->status;
  const MsFaultText message = w->message;
  ms_free(w);
  ms_shield_enter();
  prm_work_ended(id, status, message);
  ms_shield_exit();
}

static void prm_work_ended(MsPromise id, MsGuardStatus status, MsFaultText message) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) {
    ms_fault_text_free(&message);
    return;
  }
  const size_t row = (size_t)found;
  MsPromiseCell *const cell = promise_at(row);
  if (!ms_sched_can_park()) {
    const uint64_t m0 = cell_meta(cell);
    const uint16_t flags0 = meta_flags(m0);
    const bool interrupted0 = (flags0 & (FLAG_TIMED_OUT | FLAG_STOPPED)) != 0;
    const bool drops_result =
        meta_state(m0) == STATE_PENDING && (flags0 & FLAG_HAS_RESULT) != 0 &&
        ((flags0 & FLAG_HELD) != 0 && status != MS_GUARD_FAULT ? (flags0 & FLAG_HELD_ERROR) != 0 && interrupted0
                                                               : true);
    if (cell->closure != NULL || (drops_result && promise_desc_may_park(cell->desc))) {
      PrmEndedWork *const w = ms_alloc(sizeof *w);
      *w = (PrmEndedWork){.id = id, .status = status, .message = message};
      if (ms_task_spawn(prm_ended_async_entry, w, MS_SPAWN_DETACHED, 0) != 0) return;
      ms_free(w);
    }
  }
  const uint32_t gen = promise_id_gen(id);
  MsObj *const closure = cell->closure;
  cell->closure = NULL;
  status = promise_drop_closure(closure, status, &message);
  if (status == MS_GUARD_FAULT && !ms_string_is_empty(&cell->started))
    ms_fault_text_add_started(&message, ms_string_span(&cell->started));
  promise_release_started(cell);
  const uint64_t m = cell_meta(cell);
  const uint16_t flags = meta_flags(m);
  if ((flags & FLAG_SPREAD) != 0) ms_workers_spread_release(cell->spread_iso);
  if (cell->creator != 0) {
    prm_unlink_started(row, cell->creator);
    cell->creator = 0;
  }
  atomic_store_explicit(&cell->runner_task, 0, memory_order_relaxed);
  atomic_store_explicit(&cell->runner_iso, MS_NO_ISOLATE, memory_order_relaxed);
  const uint16_t done_clear = FLAG_REMOTE | FLAG_RUNNING | FLAG_SPREAD;
  const bool interrupted = (flags & (FLAG_TIMED_OUT | FLAG_STOPPED)) != 0;
  if (meta_state(m) == STATE_PENDING && (flags & FLAG_HELD) != 0 && status != MS_GUARD_FAULT) {
    const bool error = (flags & FLAG_HELD_ERROR) != 0;
    uint16_t extra_clear = FLAG_HELD | FLAG_HELD_ERROR;
    if (error && interrupted) {
      prm_release_result_guarded(cell);
      extra_clear |= FLAG_HAS_RESULT;
    }
    prm_set_state(cell, gen, error ? (interrupted ? STATE_CANCELLED : STATE_ERROR) : STATE_OK, 0,
                  (uint16_t)(done_clear | extra_clear));
  } else if (meta_state(m) == STATE_PENDING) {
    if ((flags & FLAG_HAS_RESULT) != 0) prm_release_result_guarded(cell);
    uint8_t next_state = STATE_FAILED;
    if (status == MS_GUARD_FAULT) {
      cell->report = message;
      message = (MsFaultText){0};
      next_state = STATE_FAILED;
    } else {
      next_state = status == MS_GUARD_CANCELLED || interrupted ? STATE_CANCELLED : STATE_FAILED;
    }
    if (next_state == STATE_FAILED && cell->report.bytes == NULL) {
      static const char prm_no_result_text[] = "the work ended without a result";
      cell->report.bytes = ms_alloc(sizeof prm_no_result_text - 1);
      __builtin_memcpy(cell->report.bytes, prm_no_result_text, sizeof prm_no_result_text - 1);
      cell->report.length = sizeof prm_no_result_text - 1;
    }
    prm_set_state(cell, gen, next_state, 0, (uint16_t)(done_clear | FLAG_HELD | FLAG_HELD_ERROR | FLAG_HAS_RESULT));
  } else {
    (void)cell_update_flags(cell, gen, 0, done_clear, memory_order_seq_cst);
  }
  ms_fault_text_free(&message);
  prm_wake_row(row);
}

static void prm_finish_report(size_t row, MsGuardStatus status, MsFaultText *message) {
  if (status != MS_GUARD_FAULT) return;
  MsPromiseCell *const cell = promise_at(row);
  if (!ms_string_is_empty(&cell->started)) {
    ms_fault_text_add_started(message, ms_string_span(&cell->started));
    promise_release_started(cell);
  }
  const uint64_t capture = ms_task_capture();
  if (capture != 0) ms_test_keep_fault(capture, message);
}

static void prm_work_entry(void *argument) {
  const MsPromise id =
      (MsPromise)(uintptr_t)argument;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) return;
  MsPromiseCell *const cell = promise_at((size_t)row);
  MsObj *const closure = cell->closure;
  if (closure == NULL) return;
  cell->closure = NULL;
  MsFaultText message = {0};
  PrmWork work = {.id = id, .closure = closure};
  MsGuardStatus status = ms_guard_call(prm_run_work, &work, &message);
  ms_shield_enter();
  status = promise_drop_closure(closure, status, &message);
  prm_finish_report((size_t)row, status, &message);
  prm_work_ended(id, status, message);
  ms_shield_exit();
}

static bool prm_start_task(MsPromise id, MsObj *closure, const MsString *site) {
  const size_t row = promise_new_row(id);
  MsPromiseCell *const cell = promise_at(row);
  cell->closure = closure;
  cell->creator = ms_task_current();
  cell->started_at = ms_started_next();
  prm_keep_started(cell, site);
  prm_link_started(row);
  cell_or_flags(cell, FLAG_RUNNING);
  void *const argument =
      (void *)(uintptr_t)id;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const MsTaskHandle task = ms_task_spawn(prm_work_entry, argument, MS_SPAWN_DETACHED, 0);
  if (task == 0) {
    cell_clear_flags(cell, FLAG_RUNNING);
    prm_unlink_started(row, cell->creator);
    cell->closure = NULL;
    cell->creator = 0;
    promise_release_started(cell);
    msrt_obj_drop(closure);
    ms_promise_drop(id);
    promise_fail("cannot start the work: out of stacks");
    return false;
  }
  prm_publish_runner(cell, promise_id_gen(id), task);
  return true;
}

static inline MS_ALWAYS_INLINE bool prm_queue_work(MsPromise id, MsObj *closure, const MsString *site) {
  const size_t row = promise_new_row(id);
  MsPromiseCell *const cell = promise_at(row);
  const bool single = ms_workers_limit() <= 1;
  const bool pushed =
      single ? ms_queue_push_local(ms_sched()->isolate, (uint64_t)id, closure, &cell->queue_sequence)
             : ms_queue_push(ms_sched()->isolate, (uint64_t)id, closure, ms_workers_stress(), &cell->queue_sequence);
  if (!pushed) return false;
  cell->closure = closure;
  cell->creator = ms_task_current();
  cell->started_at = ms_started_next();
  prm_keep_started(cell, site);
  prm_link_started(row);
  cell_or_flags(cell, (uint16_t)(FLAG_DEFERRED | FLAG_QUEUED | (single ? 0 : FLAG_REMOTE_WAKE)));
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
  MsPromiseCell *const cell = promise_at(row);
  cell->closure = NULL;
  cell->creator = ms_task_current();
  cell->started_at = ms_started_next();
  cell->spread_iso = target;
  prm_keep_started(cell, site);
  prm_link_started(row);
  cell_or_flags(cell, FLAG_REMOTE | FLAG_REMOTE_WAKE | FLAG_SPREAD);
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_START, .b = (uint64_t)id, .p = closure};
  if (!ms_isolate_post(target, mail)) {
    ms_mail_free(mail);
    cell_clear_flags(cell, FLAG_REMOTE | FLAG_REMOTE_WAKE | FLAG_SPREAD);
    prm_unlink_started(row, cell->creator);
    cell->creator = 0;
    promise_release_started(cell);
    return false;
  }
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
    MsPromiseCell *const cell = promise_at(row);
    cell->spread_iso = target;
    cell_or_flags(cell, FLAG_SPREAD);
    return id;
  }
  if (!prm_send_work(id, closure, site, target)) {
    ms_workers_spread_release(target);
    return prm_start_task(id, closure, site) ? id : 0;
  }
  return id;
}

static inline MS_ALWAYS_INLINE bool prm_claim_row(size_t row, MsPromise id) {
  MsPromiseCell *const cell = promise_at(row);
  const bool single = (meta_flags(cell_meta_relaxed(cell)) & FLAG_REMOTE_WAKE) == 0;
  const bool ours = single ? ms_queue_remove_local(ms_sched()->isolate, (uint64_t)id, cell->queue_sequence)
                           : ms_queue_remove(ms_sched()->isolate, (uint64_t)id, cell->queue_sequence);
  if (ours) {
    cell_clear_flags(cell, FLAG_QUEUED);
    if (cell->creator != 0) {
      prm_unlink_started(row, cell->creator);
      cell->creator = 0;
    }
  } else {
    (void)cell_update_flags(cell, promise_id_gen(id), FLAG_REMOTE, FLAG_QUEUED | FLAG_DEFERRED, memory_order_acq_rel);
    cell->closure = NULL;
  }
  return ours;
}

bool promise_claim_queued(size_t row) { return prm_claim_row(row, promise_make_id(row)); }

MsPromise ms_promise_defer(MsObj *closure) {
  const MsPromise id = ms_promise_new();
  const size_t row = promise_new_row(id);
  MsPromiseCell *const cell = promise_at(row);
  cell->closure = closure;
  cell_or_flags(cell, FLAG_DEFERRED);
  return id;
}

MsPromise ms_promise_start_idle(MsObj *closure, const MsString *site) {
  if (ms_task_count() <= 1) {
    const MsPromise id = ms_promise_defer(closure);
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0) prm_keep_started(promise_at((size_t)row), site);
    return id;
  }
  return ms_promise_start_here(closure, site);
}

static bool prm_spawn_deferred(MsPromise id, size_t row, MsPromiseCell *cell, uint32_t gen) {
  uint64_t cur = cell_meta(cell);
  for (;;) {
    if (meta_gen(cur) != gen || meta_state(cur) != STATE_PENDING || (meta_flags(cur) & FLAG_DEFERRED) == 0)
      return false;
    const uint64_t next = meta_pack(gen, STATE_PENDING, (uint16_t)((meta_flags(cur) & ~FLAG_DEFERRED) | FLAG_RUNNING));
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_acq_rel, memory_order_acquire))
      break;
  }
  cell->creator = ms_task_current();
  cell->started_at = ms_started_next();
  prm_link_started(row);
  void *const argument =
      (void *)(uintptr_t)id;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const MsTaskHandle task = ms_task_spawn(prm_work_entry, argument, MS_SPAWN_DETACHED, 0);
  if (task != 0) {
    prm_publish_runner(cell, gen, task);
    return false;
  }
  MsObj *const closure = cell->closure;
  cell->closure = NULL;
  static const char prm_no_stacks_text[] = "cannot start the work: out of stacks";
  MsFaultText message = {.bytes = ms_alloc(sizeof prm_no_stacks_text - 1), .length = sizeof prm_no_stacks_text - 1};
  __builtin_memcpy(message.bytes, prm_no_stacks_text, sizeof prm_no_stacks_text - 1);
  ms_shield_enter();
  (void)promise_drop_closure(closure, MS_GUARD_FAULT, &message);
  prm_finish_report(row, MS_GUARD_FAULT, &message);
  prm_work_ended(id, MS_GUARD_FAULT, message);
  ms_shield_exit();
  return true;
}

static inline MS_ALWAYS_INLINE bool prm_run_row(MsPromise id, size_t row, int64_t deadline, bool force_spawn,
                                                ptrdiff_t *after) {
  MsPromiseCell *const cell = promise_at(row);
  const uint16_t flags = meta_flags(cell_meta_relaxed(cell));
  if ((flags & FLAG_DEFERRED) == 0) return false;
  const bool was_queued = (flags & FLAG_QUEUED) != 0;
  const bool has_cancel = atomic_load_explicit(&cell->cancel, memory_order_acquire) != 0;
  const int64_t lim = atomic_load_explicit(&cell->limit, memory_order_acquire);
  const int64_t inherited = ms_task_defer_deadline();
  const bool has_concurrent =
      ms_task_count() > 1 || ms_isolate_count() > 1 || ms_queue_length(ms_sched()->isolate) > (was_queued ? 1u : 0u);
  const bool must_spawn =
      force_spawn || deadline != NO_TIME || inherited != NO_TIME || has_cancel || lim != NO_TIME || has_concurrent;
  if (was_queued && ms_workers_stress()) return false;
  if (must_spawn) {
    if (was_queued && !prm_claim_row(row, id)) return false;
    return prm_spawn_deferred(id, row, cell, promise_id_gen(id));
  }
  if (was_queued && !prm_claim_row(row, id)) return false;
  const uint32_t gen = promise_id_gen(id);
  if (!cell_claim_deferred(cell, gen, FLAG_RUNNING, 0)) return false;
  MsObj *const closure = cell->closure;
  cell->closure = NULL;
  MsFaultText message = {0};
  PrmWork work = {.id = id, .closure = closure};
  MsGuardStatus status = ms_guard_call(prm_run_work, &work, &message);
  ms_shield_enter();
  status = promise_drop_closure(closure, status, &message);
  prm_finish_report(row, status, &message);
  prm_work_ended(id, status, message);
  *after = promise_row_of(id);
  ms_shield_exit();
  return true;
}

bool promise_run_deferred(MsPromise id, int64_t deadline, bool force_spawn) {
  ptrdiff_t row = promise_row_of(id);
  return row >= 0 && prm_run_row(id, (size_t)row, deadline, force_spawn, &row);
}

MS_ALWAYS_INLINE ptrdiff_t promise_run_row(MsPromise id, size_t row, int64_t deadline) {
  ptrdiff_t after = (ptrdiff_t)row;
  (void)prm_run_row(id, row, deadline, false, &after);
  return after;
}

static void prm_send_ended(MsPromise id, MsGuardStatus status, MsFaultText message) {
  MsFaultText detail = {.detail = message.detail};
  ms_fault_text_free(&detail);
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE,
                   .a = MAIL_ENDED | ((uint64_t)status << 8),
                   .b = (uint64_t)id,
                   .c = message.length,
                   .p = message.bytes};
  if (!ms_isolate_post(promise_owner_of(id), mail)) {
    ms_mail_free(mail);
    ms_free(message.bytes);
  }
}

bool promise_run_foreign_deferred(MsPromise id, MsPromiseCell *cell, uint64_t m) {
  const uint32_t gen = promise_id_gen(id);
  uint64_t cur = m;
  for (;;) {
    if (meta_gen(cur) != gen || meta_state(cur) != STATE_PENDING) return false;
    const uint16_t fl = meta_flags(cur);
    if ((fl & (FLAG_DEFERRED | FLAG_QUEUED)) != FLAG_DEFERRED) return false;
    const uint64_t next =
        meta_pack(gen, STATE_PENDING, (uint16_t)((fl & ~FLAG_DEFERRED) | FLAG_REMOTE | FLAG_REMOTE_WAKE));
    if (atomic_compare_exchange_weak_explicit(&cell->meta, &cur, next, memory_order_acq_rel, memory_order_acquire))
      break;
  }
  MsObj *const closure = cell->closure;
  cell->closure = NULL;
  return !promise_run_taken(id, closure);
}

/* ---- stolen work & isolate mail ---- */

static void prm_taken_entry(void *argument) {
  PrmWork *const work = argument;
  const MsPromise id = work->id;
  uint64_t m = 0;
  MsPromiseCell *const cell = promise_cell_any(id, &m);
  if (cell != NULL) prm_publish_runner(cell, promise_id_gen(id), ms_task_current());
  MsFaultText message = {0};
  MsGuardStatus status = ms_guard_call(prm_run_work, work, &message);
  ms_shield_enter();
  status = promise_drop_closure(work->closure, status, &message);
  ms_free(work);
  if (cell != NULL) {
    atomic_store_explicit(&cell->runner_task, 0, memory_order_relaxed);
    atomic_store_explicit(&cell->runner_iso, MS_NO_ISOLATE, memory_order_relaxed);
  }
  if (status == MS_GUARD_FAULT && ms_task_capture() != 0) ms_test_keep_fault(ms_task_capture(), &message);
  prm_send_ended(id, status, message);
  ms_shield_exit();
}

static MsFaultText prm_no_stacks_message(void) {
  static const char prm_no_stacks_text[] = "cannot start the work: out of stacks";
  MsFaultText message = {.bytes = ms_alloc(sizeof prm_no_stacks_text - 1), .length = sizeof prm_no_stacks_text - 1};
  __builtin_memcpy(message.bytes, prm_no_stacks_text, sizeof prm_no_stacks_text - 1);
  return message;
}

static void prm_drop_taken_entry(void *argument) {
  PrmWork *const work = argument;
  const MsPromise id = work->id;
  MsObj *const closure = work->closure;
  ms_free(work);
  ms_shield_enter();
  MsFaultText message = prm_no_stacks_message();
  (void)promise_drop_closure(closure, MS_GUARD_FAULT, &message);
  prm_work_ended(id, MS_GUARD_FAULT, message);
  ms_shield_exit();
}

bool promise_run_taken(MsPromise id, MsObj *closure) {
  PrmWork *const work = ms_alloc(sizeof *work);
  *work = (PrmWork){.id = id, .closure = closure};
  if (ms_task_spawn(prm_taken_entry, work, MS_SPAWN_DETACHED, 0) != 0) return true;
  if (closure != NULL && !ms_sched_can_park()) {
    MsMail *const mail = ms_mail_alloc();
    *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_DROP_CLOSURE, .b = (uint64_t)id, .p = closure};
    if (ms_isolate_post(promise_owner_of(id), mail)) {
      ms_free(work);
      return false;
    }
    ms_mail_free(mail);
  }
  MsFaultText message = prm_no_stacks_message();
  (void)promise_drop_closure(closure, MS_GUARD_FAULT, &message);
  ms_free(work);
  prm_send_ended(id, MS_GUARD_FAULT, message);
  return false;
}

static void prm_drop_deferred_entry(void *argument) {
  PrmWork *const work = argument;
  const MsPromise id = work->id;
  MsObj *const closure = work->closure;
  ms_free(work);
  ms_shield_enter();
  MsFaultText drop_msg = {0};
  (void)promise_drop_closure(closure, MS_GUARD_CANCELLED, &drop_msg);
  ms_fault_text_free(&drop_msg);
  prm_work_ended(id, MS_GUARD_CANCELLED, (MsFaultText){0});
  ms_shield_exit();
}

void promise_drop_deferred_async(MsPromise id, MsObj *closure) {
  PrmWork *const work = ms_alloc(sizeof *work);
  *work = (PrmWork){.id = id, .closure = closure};
  if (ms_task_spawn(prm_drop_deferred_entry, work, MS_SPAWN_DETACHED, 0) != 0) return;
  ms_free(work);
  MsFaultText drop_msg = {0};
  (void)promise_drop_closure(closure, MS_GUARD_CANCELLED, &drop_msg);
  ms_fault_text_free(&drop_msg);
  prm_work_ended(id, MS_GUARD_CANCELLED, (MsFaultText){0});
}

bool promise_run_own(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) return false;
  const size_t row = (size_t)found;
  MsPromiseCell *const cell = promise_at(row);
  if (!cell_claim_deferred(cell, promise_id_gen(id), FLAG_RUNNING, FLAG_QUEUED)) return false;
  void *const argument =
      (void *)(uintptr_t)id;  // NOLINT(performance-no-int-to-ptr): the id travels as the argument word
  const MsTaskHandle task = ms_task_spawn(prm_work_entry, argument, MS_SPAWN_DETACHED, 0);
  if (task == 0) {
    MsObj *const closure = cell->closure;
    cell->closure = NULL;
    static const char prm_no_stacks_text[] = "cannot start the work: out of stacks";
    MsFaultText message = {.bytes = ms_alloc(sizeof prm_no_stacks_text - 1), .length = sizeof prm_no_stacks_text - 1};
    __builtin_memcpy(message.bytes, prm_no_stacks_text, sizeof prm_no_stacks_text - 1);
    ms_shield_enter();
    (void)promise_drop_closure(closure, MS_GUARD_FAULT, &message);
    prm_finish_report(row, MS_GUARD_FAULT, &message);
    prm_work_ended(id, MS_GUARD_FAULT, message);
    ms_shield_exit();
    return false;
  }
  prm_publish_runner(cell, promise_id_gen(id), task);
  return true;
}

void promise_mail(MsMail *mail) {
  const uint64_t op = mail->a & 0xffu;
  const MsPromise id = (MsPromise)mail->b;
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
    promise_stop(id, true);
    ms_mail_free(mail);
    return;
  }
  if (op == MAIL_CANCEL) {
    ms_task_cancel((MsTaskHandle)mail->b);
  } else if (op == MAIL_LIMIT) {
    if (promise_row_of(id) >= 0) ms_sched_arm((uint64_t)id, (int64_t)mail->c);
  } else if (op == MAIL_DROP) {
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0) {
      MsPromiseCell *const cell = promise_at((size_t)row);
      if (promise_cell_settled(cell, cell_meta_relaxed(cell))) promise_free_row((size_t)row);
    }
  } else if (op == MAIL_DROP_CLOSURE) {
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0) {
      MsPromiseCell *const cell = promise_at((size_t)row);
      if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_QUEUED) != 0) (void)promise_claim_queued((size_t)row);
      cell->closure = NULL;
    }
    MsObj *const closure = mail->p != NULL ? (MsObj *)__builtin_assume_aligned(mail->p, _Alignof(MsObj)) : NULL;
    PrmWork *const work = ms_alloc(sizeof *work);
    *work = (PrmWork){.id = id, .closure = closure};
    if (ms_task_spawn(prm_drop_taken_entry, work, MS_SPAWN_DETACHED, 0) == 0) {
      ms_free(work);
      MsFaultText message = prm_no_stacks_message();
      (void)promise_drop_closure(closure, MS_GUARD_FAULT, &message);
      prm_work_ended(id, MS_GUARD_FAULT, message);
    }
  } else if (op == MAIL_ENDED) {
    const ptrdiff_t row = promise_row_of(id);
    if (row >= 0) {
      MsPromiseCell *const cell = promise_at((size_t)row);
      if ((meta_flags(cell_meta_relaxed(cell)) & FLAG_QUEUED) != 0) (void)promise_claim_queued((size_t)row);
      cell->closure = NULL;
    }
    const MsFaultText message = {.bytes = mail->p, .length = mail->c};
    prm_work_ended(id, (MsGuardStatus)(mail->a >> 8 & 0xffu), message);
  }
  ms_mail_free(mail);
}

void promise_discard_mail(MsMail *mail) {
  if (mail->kind != MS_MAIL_PROMISE) return;
  const uint32_t op = (uint32_t)(mail->a & 0xffu);
  if (op == MAIL_ENDED)
    ms_free(mail->p);
  else if ((op == MS_MAIL_START || op == MAIL_DROP_CLOSURE) && mail->p != NULL)
    msrt_obj_drop((MsObj *)__builtin_assume_aligned(mail->p, _Alignof(MsObj)));
}

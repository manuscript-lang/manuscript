/* Stopping and ending promises. See promise.h. */
#include "runtime/core/promise_table.h"

#include "runtime/core/cancel.h"
#include "runtime/core/fault.h"
#include "runtime/core/fault_kept.h"
#include "runtime/core/group.h"
#include "runtime/core/isolate.h"
#include "runtime/core/promise_remote.h"
#include "runtime/core/queue.h"
#include "runtime/core/worker.h"

/* ---- stopping and ending ---- */

/* Asks the work of `id` to stop at its next cancellation point. May drain mail, invalidating cached table pointers. */
void promise_request_cancel(MsPromise id) {
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) {
    return;
  }
  size_t row = (size_t)found;
  Hot *hot = &promise_table.hot.ptr[row];
  Cold *cold = &promise_table.cold.ptr[row];
  if ((hot->flags & FLAG_QUEUED) != 0) {
    if (promise_claim_queued(row)) {
      hot->flags &= (uint16_t)~FLAG_DEFERRED;
      MsObj *const closure = cold->closure;
      cold->closure = NULL;
      if (closure != NULL) {
        msrt_obj_drop(closure);
      }
      const ptrdiff_t again = promise_row_of(id);
      if (again >= 0 && promise_table.hot.ptr[again].state == STATE_PENDING) {
        promise_table.hot.ptr[again].state = STATE_CANCELLED;
        promise_wake((size_t)again);
      }
      return;
    }
    hot = &promise_table.hot.ptr[row];
    cold = &promise_table.cold.ptr[row];
  }
  if ((hot->flags & FLAG_REMOTE) != 0) {
    if (cold->runner_task == 0 && ms_isolate_has_mail()) {
      ms_sched_drain_mail();
      found = promise_row_of(id);
      if (found < 0 || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) == 0) {
        return;
      }
      row = (size_t)found;
      hot = &promise_table.hot.ptr[row];
      cold = &promise_table.cold.ptr[row];
    }
    if (cold->runner_task == 0) {
      if ((hot->flags & FLAG_WANT_CANCEL) == 0) {
        hot->flags |= FLAG_WANT_CANCEL; /* applied when the runner says which task it is */
        ms_isolate_want_cancel_add(1);
        ms_sched_drain_mail(); /* close the window with a quiet MAIL_STARTED posted just before */
      }
      return;
    }
    MsMail *const mail = ms_alloc(sizeof *mail);
    *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_CANCEL, .b = cold->runner_task};
    if (!ms_isolate_post(cold->runner, mail)) {
      ms_free(mail);
    }
    return;
  }
  if (cold->closure != NULL && cold->task != 0) {
    ms_task_cancel(cold->task);
  }
}

/* Ends the descriptor wait of a pending promise. */
void promise_leave_fd(MsPromise id, size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  if (cold->fd >= 0) {
    ms_sched_fd_wait_end((uint64_t)id, cold->fd);
    cold->fd = -1;
  }
}

void promise_stop(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0 || promise_table.hot.ptr[found].state != STATE_PENDING) {
    return;
  }
  const size_t row = (size_t)found;
  Hot *const hot = &promise_table.hot.ptr[row];
  Cold *const cold = &promise_table.cold.ptr[row];
  if ((hot->flags & FLAG_QUEUED) != 0) {
    (void)promise_claim_queued(row);
  }
  if ((cold->closure != NULL && (hot->flags & FLAG_DEFERRED) == 0) || (hot->flags & FLAG_REMOTE) != 0) {
    hot->flags |= FLAG_STOPPED;
    promise_request_cancel(id);
    return;
  }
  if ((hot->flags & FLAG_DEFERRED) != 0) {
    hot->flags &= (uint16_t)~FLAG_DEFERRED;
    MsObj *const closure = cold->closure;
    cold->closure = NULL;
    msrt_obj_drop(closure);
  }
  promise_leave_fd(id, row);
  MsPromiseRetry retry = cold->retry;
  cold->retry = NULL;
  if (retry != NULL) {
    (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
  }
  const ptrdiff_t again = promise_row_of(id);
  if (again >= 0 && promise_table.hot.ptr[again].state == STATE_PENDING) {
    promise_table.hot.ptr[again].state = STATE_CANCELLED;
    promise_wake((size_t)again);
  }
}

void ms_promise_cancel(MsPromise id) {
  if (promise_is_foreign(id)) {
    ms_remote_cancel(id);
    return;
  }
  promise_stop(id);
}

void ms_promise_on_cancel(MsPromise id, int64_t cancel) {
  if (promise_is_foreign(id)) {
    ms_remote_on_cancel(id, cancel);
    return;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return;
  }
  const int64_t previous = promise_table.cold.ptr[row].cancel;
  promise_table.cold.ptr[row].cancel = cancel;
  if (previous != 0) {
    ms_cancel_unregister(previous, id);
  }
  if (ms_cancel_register(cancel, id)) {
    promise_stop(id);
  }
}

void ms_promise_drain(MsPromise id, int64_t drain, int64_t grace_ns) {
  if (promise_is_foreign(id)) {
    ms_remote_drain(id, drain, grace_ns);
    return;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row >= 0) {
    promise_table.cold.ptr[row].drain = drain;
    promise_table.cold.ptr[row].grace = grace_ns;
  }
}

void ms_promise_limit(MsPromise id, int64_t timeout_ns) {
  if (promise_is_foreign(id)) {
    ms_remote_limit(id, timeout_ns);
    return;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return;
  }
  const int64_t at = ms_sched_now() + (timeout_ns > 0 ? timeout_ns : 0);
  promise_table.cold.ptr[row].limit = at;
  ms_sched_arm((uint64_t)id, at);
}

/* Parks the caller until `id` wakes it, `at_ns` passes (negative: never) or a cancel arrives; returns the wake
 * result (0 posted, MS_WAIT_TIMEOUT, MS_WAIT_CANCELLED). */
uint32_t promise_park_on(MsPromise id, int64_t at_ns) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return 0;
  }
  /* The row names the parked task itself: no token is made for a wait on one promise. A promise can be ended by two
   * tasks at once (the one that drops it and an owner's ask to end it), and the row holds one word: a waiter that
   * finds another's keeps it and wakes it when it leaves, so the end's wake reaches both. A woken waiter checks
   * its condition again, so the extra wake costs nothing. */
  const uint64_t word = ms_task_wait_word();
  const uint64_t earlier = promise_table.hot.ptr[row].token;
  promise_table.hot.ptr[row].token = word;
  const uint32_t result = ms_task_park_word(at_ns, (promise_table.hot.ptr[row].flags & FLAG_REMOTE_WAKE) != 0);
  const ptrdiff_t after = promise_row_of(id);
  if (after >= 0 && promise_table.hot.ptr[after].token == word) {
    promise_table.hot.ptr[after].token = earlier == word ? 0 : earlier;
  } else if (earlier != 0 && earlier != word) {
    ms_token_post(earlier, 1);
  }
  return result;
}

/* Ends the work of a pending promise: a promise with a drain switch is told first and cancelled only when its grace
 * runs out; any other is cancelled now. */
static void give_notice(MsPromise id, size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  const int64_t drain = cold->drain;
  if (drain == 0) {
    promise_request_cancel(id);
    return;
  }
  cold->drain = 0;
  const int64_t now = ms_sched_now();
  if (cold->grace >= 0 && (cold->limit == NO_TIME || cold->grace < cold->limit - now)) {
    ms_promise_limit(id, cold->grace);
  }
  ms_cancel_fire(drain);
}

/* Whether the row holds a result nobody took. */
static bool has_result(size_t row) {
  return promise_table.hot.ptr[row].state == STATE_OK && promise_result_bytes(&promise_table.cold.ptr[row]) != NULL;
}

/* Whether the row finished and its work is gone, so there is nothing to end. */
MS_ALWAYS_INLINE bool promise_row_settled(size_t row) {
  const Hot *const hot = &promise_table.hot.ptr[row];
  const Cold *const cold = &promise_table.cold.ptr[row];
  return hot->state != STATE_PENDING && cold->closure == NULL && cold->cancel == 0 &&
         (hot->flags & (FLAG_QUEUED | FLAG_DEFERRED | FLAG_REMOTE)) == 0;
}

bool ms_promise_end(MsPromise id) {
  if (promise_is_foreign(id)) {
    return ms_remote_end(id);
  }
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) {
    return false;
  }
  Hot *hot = &promise_table.hot.ptr[found];
  Cold *const cold = &promise_table.cold.ptr[found];
  if (promise_row_settled((size_t)found)) {
    return has_result((size_t)found);
  }
  if (cold->cancel != 0) {
    ms_cancel_unregister(cold->cancel, id);
    cold->cancel = 0;
  }
  if ((hot->flags & FLAG_QUEUED) != 0) {
    (void)promise_claim_queued((size_t)found);
  }
  if ((hot->flags & FLAG_DEFERRED) != 0) {
    hot->flags &= (uint16_t)~FLAG_DEFERRED;
    MsObj *const closure = cold->closure;
    cold->closure = NULL;
    msrt_obj_drop(closure);
  }
  if (hot->state == STATE_PENDING) {
    promise_leave_fd(id, (size_t)found);
  }
  if (hot->state == STATE_PENDING && cold->retry != NULL) {
    MsPromiseRetry retry = cold->retry;
    cold->retry = NULL;
    (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
  }
  if (promise_table.cold.ptr[found].closure != NULL || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) != 0) {
    if (promise_table.hot.ptr[found].state == STATE_PENDING) {
      give_notice(id, (size_t)found);
    }
    ms_shield_enter();
    while ((found = promise_row_of(id)) >= 0 &&
         (promise_table.cold.ptr[found].closure != NULL || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) != 0)) {
      (void)promise_park_on(id, -1);
    }
    ms_shield_exit();
  }
  found = promise_row_of(id);
  return found >= 0 && has_result((size_t)found);
}

/* Frees the settled row: its result, start line, report and watches. */
MS_ALWAYS_INLINE void promise_free_row(size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  if (cold->result != NULL || cold->small_result) {
    promise_release_result(row);
  }
  promise_release_started(cold);
  ms_fault_text_free(&cold->report);
  Hot *const hot = &promise_table.hot.ptr[row];
  if ((hot->flags & FLAG_WATCHED) != 0) {
    promise_post_watches(row);
  }
  hot->state = STATE_FREE;
  if (hot->generation < GENERATION_MASK) {
    row_list_push(&promise_table.free_rows, (uint32_t)row);
  } /* else the row has used every generation: it is never reused, so an old id of it can never match a new promise */
}

void ms_promise_drop(MsPromise id) {
  if (promise_is_foreign(id)) {
    ms_remote_drop(id);
    return;
  }
  ptrdiff_t found = promise_row_of(id);
  if (found >= 0 && !promise_row_settled((size_t)found)) {
    (void)ms_promise_end(id);
    found = promise_row_of(id);
  }
  if (found >= 0) {
    promise_free_row((size_t)found);
  }
}

MS_ALWAYS_INLINE bool ms_promise_close(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0 && !promise_is_foreign(id)) {
    return false; /* the usual end: taking the result freed the row */
  }
  if (found >= 0 && promise_row_settled((size_t)found) && !has_result((size_t)found)) {
    promise_free_row((size_t)found);
    return false;
  }
  if (ms_promise_end(id)) {
    return true;
  }
  ms_promise_drop(id);
  return false;
}

MsFaultText ms_promise_fault_report(MsPromise id) {
  if (promise_is_foreign(id)) {
    return ms_remote_fault_report(id);
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.cold.ptr[row].report.bytes == NULL) {
    return (MsFaultText){0};
  }
  return ms_fault_text_clone(&promise_table.cold.ptr[row].report);
}

/* A cancelled frame ends the promises it started at or above its start number above `base`, newest first: the work
 * borrows the frame's values, so it must end before they do. Work on this task's own stack (a deferred promise)
 * ends with it, and joining it would wait on itself. */
static ptrdiff_t next_to_end(MsTaskHandle me, uint64_t base) {
  for (uint32_t at = ms_task_started_head(me); at != 0; at = promise_table.cold.ptr[at - 1].next_started) {
    const Cold *const cold = &promise_table.cold.ptr[at - 1];
    const uint16_t flags = promise_table.hot.ptr[at - 1].flags;
    const bool elsewhere = (flags & (FLAG_QUEUED | FLAG_REMOTE)) != 0;
    if (cold->started_at > base &&
      (elsewhere || (cold->closure != NULL && cold->task != 0 && cold->task != me))) {
      return (ptrdiff_t)at - 1;
    }
  }
  return -1;
}

void promise_end_started(uint64_t base) {
  const MsTaskHandle me = ms_task_current();
  ptrdiff_t row = 0;
  while ((row = next_to_end(me, base)) >= 0) {
    (void)ms_promise_end(promise_make_id((size_t)row));
  }
}

/* Posts a fault and returns: the caller releases what it holds and returns at once. */
void promise_fail(const char *text) { ms_fault_post_text(MS_FAULT_KIND_FAULT, text); }

void promise_release_result(size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  uint8_t *const bytes = promise_result_bytes(cold);
  if (bytes != NULL) {
    ms_slot_drop_owned(cold->desc, bytes);
    ms_free(cold->result);
  }
  cold->result = NULL;
  cold->small_result = false;
  cold->desc = NULL;
}

/* Posts the tokens of the isolates watching `row` and forgets them. */
void promise_post_watches(size_t row) {
  Hot *const hot = &promise_table.hot.ptr[row];
  size_t kept = 0;
  for (size_t i = 0; i < promise_table.watches.len; i++) {
    const Watch watch = promise_table.watches.ptr[i];
    if (watch.row == row && watch.generation == hot->generation) {
      ms_token_post_remote(watch.token, 0);
    } else {
      promise_table.watches.ptr[kept++] = watch;
    }
  }
  promise_table.watches.len = kept;
  hot->flags &= (uint16_t)~FLAG_WATCHED;
}

static void drop_queued_work(void *work) { msrt_obj_drop((MsObj *)__builtin_assume_aligned(work, _Alignof(MsObj))); }

void ms_promises_teardown(void) {
  ms_queue_release(ms_sched()->isolate, drop_queued_work); /* work no thief took; stolen work belongs to the thief */
  ms_groups_teardown();
  ms_cancel_teardown();
  for (size_t row = 0; row < promise_table.hot.len; row++) {
    if (promise_table.hot.ptr[row].state != STATE_FREE) {
      promise_release_result(row);
      promise_release_started(&promise_table.cold.ptr[row]);
      ms_fault_text_free(&promise_table.cold.ptr[row].report);
    }
  }
  ms_free(promise_table.hot.ptr);
  ms_free(promise_table.cold.ptr);
  ms_free(promise_table.free_rows.ptr);
  ms_free(promise_table.watches.ptr);
  promise_table = (Table){0};
}


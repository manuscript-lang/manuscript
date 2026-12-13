/* promise_end.c: stopping/ending promises, teardown, and cross-isolate remote calls. */
#include "runtime/core/promise_table.h"

#include <string.h>

#include "base/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/scheduler.h"

/* ---- stopping and ending ---- */

/* Drops the closure a deferred or claimed-from-queue promise will never run. */
static void pend_drop_closure(Hot *hot, Cold *cold) {
  hot_clear_flags(hot, FLAG_DEFERRED);
  MsObj *const closure = cold->closure;
  cold->closure = NULL;
  if (closure != NULL) msrt_obj_drop(closure);
}

/* Settles `id` as cancelled if it is still pending, waking its waiters. */
static void pend_cancelled(MsPromise id) {
  const ptrdiff_t again = promise_row_of(id);
  if (again >= 0 && hot_state(promise_hot((size_t)again)) == STATE_PENDING) {
    hot_set_state(promise_hot((size_t)again), STATE_CANCELLED);
    promise_wake((size_t)again);
  }
}

void promise_request_cancel(MsPromise id) {
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) return;
  size_t row = (size_t)found;
  Hot *hot = promise_hot(row);
  Cold *cold = &promise_table.cold.ptr[row];
  if ((hot_flags(hot) & FLAG_QUEUED) != 0) {
    if (promise_claim_queued(row)) {
      pend_drop_closure(hot, cold);
      pend_cancelled(id);
      return;
    }
    hot = promise_hot(row);
    cold = &promise_table.cold.ptr[row];
  }
  if ((hot_flags(hot) & FLAG_REMOTE) != 0) {
    if (cold->runner_task == 0 && ms_isolate_has_mail()) {
      ms_sched_drain_mail();
      found = promise_row_of(id);
      if (found < 0 || (hot_flags(promise_hot((size_t)found)) & FLAG_REMOTE) == 0) return;
      row = (size_t)found;
      hot = promise_hot(row);
      cold = &promise_table.cold.ptr[row];
    }
    if (cold->runner_task == 0) {
      if ((hot_flags(hot) & FLAG_WANT_CANCEL) == 0) {
        hot_or_flags(hot, FLAG_WANT_CANCEL);
        ms_isolate_want_cancel_add(1);
        ms_sched_drain_mail();
      }
      return;
    }
    MsMail *const mail = ms_mail_alloc();
    *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_CANCEL, .b = cold->runner_task};
    if (!ms_isolate_post(cold->runner, mail)) ms_mail_free(mail);
    return;
  }
  if (cold->closure != NULL && cold->task != 0) ms_task_cancel(cold->task);
}

void promise_stop(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0 || hot_state(promise_hot((size_t)found)) != STATE_PENDING) return;
  const size_t row = (size_t)found;
  Hot *const hot = promise_hot(row);
  Cold *const cold = &promise_table.cold.ptr[row];
  if ((hot_flags(hot) & FLAG_QUEUED) != 0) (void)promise_claim_queued(row);
  if ((cold->closure != NULL && (hot_flags(hot) & FLAG_DEFERRED) == 0) || (hot_flags(hot) & FLAG_REMOTE) != 0) {
    hot_or_flags(hot, FLAG_STOPPED);
    promise_request_cancel(id);
    return;
  }
  if ((hot_flags(hot) & FLAG_DEFERRED) != 0) pend_drop_closure(hot, cold);
  MsPromiseRetry retry = cold->retry;
  cold->retry = NULL;
  if (retry != NULL) (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
  pend_cancelled(id);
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
  if (row < 0) return;
  const int64_t previous = promise_table.cold.ptr[row].cancel;
  promise_table.cold.ptr[row].cancel = cancel;
  if (previous != 0) ms_cancel_unregister(previous, id);
  if (ms_cancel_register(cancel, id)) promise_stop(id);
}

void ms_promise_limit(MsPromise id, int64_t timeout_ns) {
  if (promise_is_foreign(id)) {
    ms_remote_limit(id, timeout_ns);
    return;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) return;
  const int64_t at = ms_sched_now() + (timeout_ns > 0 ? timeout_ns : 0);
  promise_table.cold.ptr[row].limit = at;
  ms_sched_arm((uint64_t)id, at);
}

uint32_t promise_park_on(MsPromise id, int64_t at_ns) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) return 0;
  Hot *const hot = promise_hot((size_t)row);
  const uint64_t word = ms_task_wait_word();
  const uint64_t earlier = hot->token;
  hot->token = word;
  const uint32_t result = ms_task_park_word(at_ns, (hot_flags(hot) & FLAG_REMOTE_WAKE) != 0);
  const ptrdiff_t after = promise_row_of(id);
  if (after >= 0 && promise_hot((size_t)after)->token == word)
    promise_hot((size_t)after)->token = earlier == word ? 0 : earlier;
  else if (earlier != 0 && earlier != word)
    ms_token_post(earlier);
  return result;
}

static bool pend_has_result(size_t row) {
  return hot_state(promise_hot(row)) == STATE_OK && promise_result_bytes(&promise_table.cold.ptr[row]) != NULL;
}

MS_ALWAYS_INLINE bool promise_row_settled(size_t row) {
  const Hot *const hot = promise_hot(row);
  const Cold *const cold = &promise_table.cold.ptr[row];
  return hot_state(hot) != STATE_PENDING && cold->closure == NULL && cold->cancel == 0 &&
         (hot_flags(hot) & (FLAG_QUEUED | FLAG_DEFERRED | FLAG_REMOTE)) == 0;
}

bool ms_promise_end(MsPromise id) {
  if (promise_is_foreign(id)) return ms_remote_end(id);
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) return false;
  Hot *hot = promise_hot((size_t)found);
  Cold *const cold = &promise_table.cold.ptr[found];
  if (promise_row_settled((size_t)found)) return pend_has_result((size_t)found);
  if (cold->cancel != 0) {
    ms_cancel_unregister(cold->cancel, id);
    cold->cancel = 0;
  }
  if ((hot_flags(hot) & FLAG_QUEUED) != 0) (void)promise_claim_queued((size_t)found);
  if ((hot_flags(hot) & FLAG_DEFERRED) != 0) pend_drop_closure(hot, cold);
  if (hot_state(hot) == STATE_PENDING && cold->retry != NULL) {
    MsPromiseRetry retry = cold->retry;
    cold->retry = NULL;
    (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
  }
  if (promise_table.cold.ptr[found].closure != NULL || (hot_flags(promise_hot((size_t)found)) & FLAG_REMOTE) != 0) {
    if (hot_state(promise_hot((size_t)found)) == STATE_PENDING) promise_request_cancel(id);
    ms_shield_enter();
    while ((found = promise_row_of(id)) >= 0 && (promise_table.cold.ptr[found].closure != NULL ||
                                                 (hot_flags(promise_hot((size_t)found)) & FLAG_REMOTE) != 0)) {
      (void)promise_park_on(id, -1);
    }
    ms_shield_exit();
  }
  found = promise_row_of(id);
  return found >= 0 && pend_has_result((size_t)found);
}

MS_ALWAYS_INLINE void promise_free_row(size_t row) {
  Cold *const cold = &promise_table.cold.ptr[row];
  if (cold->result != NULL || cold->small_result) promise_release_result(row);
  promise_release_started(cold);
  ms_fault_text_free(&cold->report);
  Hot *const hot = promise_hot(row);
  if ((hot_flags(hot) & FLAG_WATCHED) != 0) promise_post_watches(row);
  hot_set_state(hot, STATE_FREE);
  if (hot_gen(hot) < GENERATION_MASK) row_list_push(&promise_table.free_rows, (uint32_t)row);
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
  if (found >= 0) promise_free_row((size_t)found);
}

MS_ALWAYS_INLINE bool ms_promise_close(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0 && !promise_is_foreign(id)) return false;
  if (found >= 0 && promise_row_settled((size_t)found) && !pend_has_result((size_t)found)) {
    promise_free_row((size_t)found);
    return false;
  }
  if (ms_promise_end(id)) return true;
  ms_promise_drop(id);
  return false;
}

MsFaultText ms_promise_fault_report(MsPromise id) {
  if (promise_is_foreign(id)) return ms_remote_fault_report(id);
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.cold.ptr[row].report.bytes == NULL) return (MsFaultText){0};
  return ms_fault_text_clone(&promise_table.cold.ptr[row].report);
}

static ptrdiff_t pend_next_to_end(MsTaskHandle me, uint64_t base) {
  for (uint32_t at = ms_task_started_head(me); at != 0; at = promise_table.cold.ptr[at - 1].next_started) {
    const Cold *const cold = &promise_table.cold.ptr[at - 1];
    const uint16_t flags = hot_flags(promise_hot((size_t)(at - 1)));
    const bool elsewhere = (flags & (FLAG_QUEUED | FLAG_REMOTE)) != 0;
    if (cold->started_at > base && (elsewhere || (cold->closure != NULL && cold->task != 0 && cold->task != me)))
      return (ptrdiff_t)at - 1;
  }
  return -1;
}

void promise_end_started(uint64_t base) {
  const MsTaskHandle me = ms_task_current();
  ptrdiff_t row = 0;
  while ((row = pend_next_to_end(me, base)) >= 0) (void)ms_promise_end(promise_make_id((size_t)row));
}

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

void promise_post_watches(size_t row) {
  Hot *const hot = promise_hot(row);
  const uint32_t gen = hot_gen(hot);
  size_t kept = 0;
  for (size_t i = 0; i < promise_table.watches.len; i++) {
    const Watch watch = promise_table.watches.ptr[i];
    if (watch.row == row && watch.generation == gen)
      ms_token_post_remote(watch.token);
    else
      promise_table.watches.ptr[kept++] = watch;
  }
  promise_table.watches.len = kept;
  hot_clear_flags(hot, FLAG_WATCHED);
}

static void pend_drop_queued_work(void *work) {
  msrt_obj_drop((MsObj *)__builtin_assume_aligned(work, _Alignof(MsObj)));
}

void ms_promises_teardown(void) {
  ms_queue_release(ms_sched()->isolate, pend_drop_queued_work);
  ms_groups_teardown();
  ms_cancel_teardown();
  for (size_t row = 0; row < promise_table.hot_len; row++) {
    Hot *const hot = promise_hot(row);
    if (hot_state(hot) != STATE_FREE) {
      promise_release_result(row);
      promise_release_started(&promise_table.cold.ptr[row]);
      ms_fault_text_free(&promise_table.cold.ptr[row].report);
      hot_set_state(hot, STATE_FREE);
    }
  }
  ms_free(promise_table.cold.ptr);
  ms_free(promise_table.free_rows.ptr);
  ms_free(promise_table.watches.ptr);
  promise_table = (Table){0};
}

/* ---- cross-isolate calls ---- */

/* A call that runs on the isolate that owns `id`: `run` does the work there, and `inline_ok` says whether the
 * owner may answer it on its mail turn rather than on a fresh task (NULL: never). */
typedef struct PremAsk PremAsk;
struct PremAsk {
  MsPromise id;
  void (*run)(PremAsk *ask);
  bool (*inline_ok)(const PremAsk *ask);
  int64_t argument;
  const MsTypeDesc *desc;
  uint8_t *out;
  int64_t answer;
  MsFaultText text;
  uint64_t token;
};

static bool prem_ask_owner(PremAsk *ask) {
  const uint32_t owner = (uint32_t)((uint64_t)ask->id >> ISOLATE_SHIFT);
  ask->token = ms_token_new(MS_TOKEN_REMOTE);
  if (ask->token == 0) return false;
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_ASK, .b = (uint64_t)ask->id, .p = ask};
  if (!ms_isolate_post(owner, mail)) {
    ms_mail_free(mail);
    ms_token_free(ask->token);
    return false;
  }
  ms_token_park_shielded(ask->token);
  ms_token_free(ask->token);
  return true;
}

static bool prem_can_inline_cancel(const PremAsk *ask) {
  const MsPromise id = ask->id;
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || hot_state(promise_hot((size_t)row)) != STATE_PENDING) return true;
  const Hot *const hot = promise_hot((size_t)row);
  const Cold *const cold = &promise_table.cold.ptr[row];
  return (hot_flags(hot) & (FLAG_DEFERRED | FLAG_QUEUED)) == 0 && cold->retry == NULL &&
         (cold->closure != NULL || (hot_flags(hot) & FLAG_REMOTE) != 0);
}

static bool prem_can_inline_on_cancel(const PremAsk *ask) {
  return !ms_cancel_fired(ask->argument) || prem_can_inline_cancel(ask);
}

static bool prem_can_inline_drop(const PremAsk *ask) {
  const ptrdiff_t row = promise_row_of(ask->id);
  if (row < 0) return true;
  if (!promise_row_settled((size_t)row)) return false;
  Cold *const cold = &promise_table.cold.ptr[row];
  if (promise_result_bytes(cold) == NULL || cold->desc == NULL) return true;
  const MsKind kind = (MsKind)cold->desc->kind;
  return kind <= MS_KIND_BOOL || kind == MS_KIND_POD || kind == MS_KIND_STRING || kind == MS_KIND_BYTES;
}

static bool prem_can_inline_end(const PremAsk *ask) {
  const ptrdiff_t row = promise_row_of(ask->id);
  if (row < 0) return true;
  const Hot *const hot = promise_hot((size_t)row);
  const Cold *const cold = &promise_table.cold.ptr[row];
  return (hot_flags(hot) & (FLAG_DEFERRED | FLAG_QUEUED)) == 0 && cold->retry == NULL;
}

static bool prem_always(const PremAsk *ask) {
  (void)ask;
  return true;
}
static void answer_watch(PremAsk *a) { a->answer = ms_promise_watch_outcome(a->id, (uint64_t)a->argument); }
static void answer_take(PremAsk *a) { a->answer = ms_promise_take(a->id, a->desc, a->out) ? 1 : 0; }
static void answer_cancel(PremAsk *a) { ms_promise_cancel(a->id); }
static void answer_limit(PremAsk *a) { ms_promise_limit(a->id, a->argument); }
static void answer_drop(PremAsk *a) { ms_promise_drop(a->id); }
static void answer_report(PremAsk *a) { a->text = ms_promise_fault_report(a->id); }
static void answer_on_cancel(PremAsk *a) { ms_promise_on_cancel(a->id, a->argument); }
static void answer_run(PremAsk *a) { a->answer = ms_promise_run_inline(a->id) ? 1 : 0; }

/* Cancels a foreign promise and either reports its settled result immediately or registers `a->argument` as a watch
 * token so the caller parks on its own isolate without spawning a 512 KiB detached task on the owner isolate. */
static void answer_end_watch(PremAsk *a) {
  const ptrdiff_t found = promise_row_of(a->id);
  if (found < 0) {
    a->answer = 0;
    return;
  }
  Hot *const hot = promise_hot((size_t)found);
  Cold *const cold = &promise_table.cold.ptr[found];
  if (promise_row_settled((size_t)found)) {
    a->answer = pend_has_result((size_t)found) ? 1 : 0;
    return;
  }
  if (cold->cancel != 0) {
    ms_cancel_unregister(cold->cancel, a->id);
    cold->cancel = 0;
  }
  if ((hot_flags(hot) & FLAG_QUEUED) != 0) (void)promise_claim_queued((size_t)found);
  if ((hot_flags(hot) & FLAG_DEFERRED) != 0) pend_drop_closure(hot, cold);
  if (hot_state(hot) == STATE_PENDING && cold->retry != NULL) {
    MsPromiseRetry retry = cold->retry;
    cold->retry = NULL;
    (void)retry(a->id, cold->retry_state, MS_WAIT_CANCELLED);
  }
  const ptrdiff_t again = promise_row_of(a->id);
  if (again < 0) {
    a->answer = 0;
    return;
  }
  if (promise_table.cold.ptr[again].closure != NULL || (hot_flags(promise_hot((size_t)again)) & FLAG_REMOTE) != 0) {
    if (hot_state(promise_hot((size_t)again)) == STATE_PENDING) promise_request_cancel(a->id);
    const ptrdiff_t after = promise_row_of(a->id);
    if (after >= 0 &&
        (promise_table.cold.ptr[after].closure != NULL || (hot_flags(promise_hot((size_t)after)) & FLAG_REMOTE) != 0)) {
      Hot *const h_after = promise_hot((size_t)after);
      watch_list_push(&promise_table.watches, (Watch){(uint32_t)after, hot_gen(h_after), (uint64_t)a->argument});
      hot_or_flags(h_after, FLAG_WATCHED);
      a->answer = -1;
      return;
    }
  }
  const ptrdiff_t fin = promise_row_of(a->id);
  a->answer = fin >= 0 && pend_has_result((size_t)fin) ? 1 : 0;
}

static int64_t prem_simple(MsPromise id, void (*run)(PremAsk *), bool (*inline_ok)(const PremAsk *), int64_t argument,
                           int64_t gone) {
  PremAsk ask = {.id = id, .run = run, .inline_ok = inline_ok, .argument = argument, .answer = gone};
  return prem_ask_owner(&ask) ? ask.answer : gone;
}

void ms_remote_cancel(MsPromise id) {
  if (promise_foreign_outcome(id) >= 0) return;
  (void)prem_simple(id, answer_cancel, prem_can_inline_cancel, 0, 0);
}
void ms_remote_limit(MsPromise id, int64_t timeout_ns) {
  if (promise_foreign_outcome(id) >= 0) return;
  (void)prem_simple(id, answer_limit, prem_always, timeout_ns, 0);
}
bool ms_remote_end(MsPromise id) {
  for (;;) {
    const uint64_t watch = ms_token_new(MS_TOKEN_REMOTE);
    if (watch == 0) return false;
    PremAsk ask = {
        .id = id, .run = answer_end_watch, .inline_ok = prem_can_inline_end, .argument = (int64_t)watch, .answer = 0};
    if (!prem_ask_owner(&ask)) {
      ms_token_free(watch);
      return false;
    }
    if (ask.answer >= 0) {
      ms_token_free(watch);
      return ask.answer != 0;
    }
    ms_token_park_shielded(watch);
    ms_token_free(watch);
  }
}
void ms_remote_drop(MsPromise id) {
  if (promise_foreign_probe(id) == MS_PROMISE_PENDING) (void)ms_remote_end(id);
  (void)prem_simple(id, answer_drop, prem_can_inline_drop, 0, 0);
}
void ms_remote_on_cancel(MsPromise id, int64_t cancel) {
  if (promise_foreign_outcome(id) >= 0) return;
  (void)prem_simple(id, answer_on_cancel, prem_can_inline_on_cancel, cancel, 0);
}
bool ms_remote_run_inline(MsPromise id) {
  if (promise_foreign_outcome(id) >= 0) return false;
  return prem_simple(id, answer_run, NULL, 0, 0) != 0;
}

bool ms_remote_watch_post(MsPromise id, uint64_t token) {
  if (promise_foreign_outcome(id) >= 0) {
    ms_token_post_remote(token);
    return true;
  }
  MsMail *const mail = ms_mail_alloc();
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_WATCH, .b = (uint64_t)id, .c = token};
  if (!ms_isolate_post((uint32_t)((uint64_t)id >> ISOLATE_SHIFT), mail)) {
    ms_mail_free(mail);
    return false;
  }
  return true;
}

bool ms_remote_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) {
  if (promise_foreign_outcome(id) != MS_PROMISE_OK) return false;
  PremAsk ask = {.id = id, .run = answer_take, .inline_ok = prem_always, .desc = desc, .out = out};
  return prem_ask_owner(&ask) && ask.answer != 0;
}

MsFaultText ms_remote_fault_report(MsPromise id) {
  if (promise_foreign_outcome(id) != MS_PROMISE_FAILED) return (MsFaultText){0};
  PremAsk ask = {.id = id, .run = answer_report, .inline_ok = prem_always};
  return prem_ask_owner(&ask) ? ask.text : (MsFaultText){0};
}

int64_t ms_remote_wait(MsPromise id, int64_t timeout_ns) {
  const int64_t fast = promise_foreign_outcome(id);
  if (fast >= 0) return fast;
  const int64_t deadline = timeout_ns >= 0 ? ms_sched_now() + timeout_ns : -1;
  for (;;) {
    const int64_t done = promise_foreign_outcome(id);
    if (done >= 0) return done;
    const uint64_t watch = ms_token_new(MS_TOKEN_REMOTE);
    if (watch == 0) return MS_PROMISE_CLOSED;
    PremAsk ask = {.id = id,
                   .run = answer_watch,
                   .inline_ok = prem_always,
                   .argument = (int64_t)watch,
                   .answer = MS_PROMISE_CLOSED};
    if (!prem_ask_owner(&ask)) {
      ms_token_free(watch);
      return MS_PROMISE_CLOSED;
    }
    if (ask.answer >= 0) {
      ms_token_free(watch);
      return ask.answer;
    }
    const uint32_t result = ms_token_park_at(watch, deadline);
    ms_token_free(watch);
    if (result == MS_WAIT_CANCELLED) {
      (void)ms_remote_end(id);
      return MS_WAITER_CANCELLED;
    }
    if (result == MS_WAIT_TIMEOUT) {
      ms_remote_cancel(id);
      return MS_PROMISE_TIMEOUT;
    }
  }
}

static bool prem_can_inline_ask(const PremAsk *ask) {
  return !promise_is_foreign(ask->id) && ask->inline_ok != NULL && ask->inline_ok(ask);
}

static void prem_serve_entry(void *argument) {
  PremAsk *const ask = argument;
  const uint64_t token = ask->token;
  ask->run(ask);
  ms_token_post_remote(token);
}

void ms_remote_serve(MsMail *mail) {
  PremAsk *const ask = mail->p;
  ms_mail_free(mail);
  if (prem_can_inline_ask(ask)) {
    const uint64_t token = ask->token;
    ask->run(ask);
    ms_token_post_remote(token);
    return;
  }
  if (ms_task_spawn(prem_serve_entry, ask, MS_SPAWN_DETACHED, 0) == 0) ms_token_post_remote(ask->token);
}

void ms_remote_watch(MsMail *mail) {
  ms_promise_watch((MsPromise)mail->b, mail->c);
  ms_mail_free(mail);
}

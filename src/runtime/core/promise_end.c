/* promise_end.c: stopping/ending promises, teardown, and cross-isolate remote calls. */
#include "runtime/core/promise_table.h"

#include <string.h>

#include "base/alloc.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/scheduler.h"

/* ---- stopping and ending ---- */

void promise_request_cancel(MsPromise id) {
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) return;
  size_t row = (size_t)found;
  Hot *hot = &promise_table.hot.ptr[row];
  Cold *cold = &promise_table.cold.ptr[row];
  if ((hot->flags & FLAG_QUEUED) != 0) {
    if (promise_claim_queued(row)) {
      hot->flags &= (uint16_t)~FLAG_DEFERRED;
      MsObj *const closure = cold->closure;
      cold->closure = NULL;
      if (closure != NULL) msrt_obj_drop(closure);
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
      if (found < 0 || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) == 0) return;
      row = (size_t)found;
      hot = &promise_table.hot.ptr[row];
      cold = &promise_table.cold.ptr[row];
    }
    if (cold->runner_task == 0) {
      if ((hot->flags & FLAG_WANT_CANCEL) == 0) {
        hot->flags |= FLAG_WANT_CANCEL;
        ms_isolate_want_cancel_add(1);
        ms_sched_drain_mail();
      }
      return;
    }
    MsMail *const mail = ms_alloc(sizeof *mail);
    *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MAIL_CANCEL, .b = cold->runner_task};
    if (!ms_isolate_post(cold->runner, mail)) ms_free(mail);
    return;
  }
  if (cold->closure != NULL && cold->task != 0) ms_task_cancel(cold->task);
}

void promise_stop(MsPromise id) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0 || promise_table.hot.ptr[found].state != STATE_PENDING) return;
  const size_t row = (size_t)found;
  Hot *const hot = &promise_table.hot.ptr[row];
  Cold *const cold = &promise_table.cold.ptr[row];
  if ((hot->flags & FLAG_QUEUED) != 0) (void)promise_claim_queued(row);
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
  MsPromiseRetry retry = cold->retry;
  cold->retry = NULL;
  if (retry != NULL) (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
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
  const uint64_t word = ms_task_wait_word();
  const uint64_t earlier = promise_table.hot.ptr[row].token;
  promise_table.hot.ptr[row].token = word;
  const uint32_t result = ms_task_park_word(at_ns, (promise_table.hot.ptr[row].flags & FLAG_REMOTE_WAKE) != 0);
  const ptrdiff_t after = promise_row_of(id);
  if (after >= 0 && promise_table.hot.ptr[after].token == word)
    promise_table.hot.ptr[after].token = earlier == word ? 0 : earlier;
  else if (earlier != 0 && earlier != word)
    ms_token_post(earlier, 1);
  return result;
}

static bool pend_has_result(size_t row) {
  return promise_table.hot.ptr[row].state == STATE_OK && promise_result_bytes(&promise_table.cold.ptr[row]) != NULL;
}

MS_ALWAYS_INLINE bool promise_row_settled(size_t row) {
  const Hot *const hot = &promise_table.hot.ptr[row];
  const Cold *const cold = &promise_table.cold.ptr[row];
  return hot->state != STATE_PENDING && cold->closure == NULL && cold->cancel == 0 &&
         (hot->flags & (FLAG_QUEUED | FLAG_DEFERRED | FLAG_REMOTE)) == 0;
}

bool ms_promise_end(MsPromise id) {
  if (promise_is_foreign(id)) return ms_remote_end(id);
  ptrdiff_t found = promise_row_of(id);
  if (found < 0) return false;
  Hot *hot = &promise_table.hot.ptr[found];
  Cold *const cold = &promise_table.cold.ptr[found];
  if (promise_row_settled((size_t)found)) return pend_has_result((size_t)found);
  if (cold->cancel != 0) {
    ms_cancel_unregister(cold->cancel, id);
    cold->cancel = 0;
  }
  if ((hot->flags & FLAG_QUEUED) != 0) (void)promise_claim_queued((size_t)found);
  if ((hot->flags & FLAG_DEFERRED) != 0) {
    hot->flags &= (uint16_t)~FLAG_DEFERRED;
    MsObj *const closure = cold->closure;
    cold->closure = NULL;
    msrt_obj_drop(closure);
  }
  if (hot->state == STATE_PENDING && cold->retry != NULL) {
    MsPromiseRetry retry = cold->retry;
    cold->retry = NULL;
    (void)retry(id, cold->retry_state, MS_WAIT_CANCELLED);
  }
  if (promise_table.cold.ptr[found].closure != NULL || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) != 0) {
    if (promise_table.hot.ptr[found].state == STATE_PENDING) promise_request_cancel(id);
    ms_shield_enter();
    while ((found = promise_row_of(id)) >= 0 &&
           (promise_table.cold.ptr[found].closure != NULL || (promise_table.hot.ptr[found].flags & FLAG_REMOTE) != 0)) {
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
  Hot *const hot = &promise_table.hot.ptr[row];
  if ((hot->flags & FLAG_WATCHED) != 0) promise_post_watches(row);
  hot->state = STATE_FREE;
  if (hot->generation < GENERATION_MASK) row_list_push(&promise_table.free_rows, (uint32_t)row);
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
    const uint16_t flags = promise_table.hot.ptr[at - 1].flags;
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
  Hot *const hot = &promise_table.hot.ptr[row];
  size_t kept = 0;
  for (size_t i = 0; i < promise_table.watches.len; i++) {
    const Watch watch = promise_table.watches.ptr[i];
    if (watch.row == row && watch.generation == hot->generation)
      ms_token_post_remote(watch.token, 0);
    else
      promise_table.watches.ptr[kept++] = watch;
  }
  promise_table.watches.len = kept;
  hot->flags &= (uint16_t)~FLAG_WATCHED;
}

static void pend_drop_queued_work(void *work) {
  msrt_obj_drop((MsObj *)__builtin_assume_aligned(work, _Alignof(MsObj)));
}

void ms_promises_teardown(void) {
  ms_queue_release(ms_sched()->isolate, pend_drop_queued_work);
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

static void prem_shielded_park(uint64_t token) {
  uint64_t value = 0;
  uint32_t result = 0;
  ms_shield_enter();
  while (ms_token_park(token, -1, &value, &result) == MS_TOKEN_OK && result != 0) {
  }
  ms_shield_exit();
}

static bool prem_ask_owner(PremAsk *ask) {
  const uint32_t owner = (uint32_t)((uint64_t)ask->id >> ISOLATE_SHIFT);
  ask->token = ms_token_new(MS_TOKEN_REMOTE);
  if (ask->token == 0) return false;
  MsMail *const mail = ms_alloc(sizeof *mail);
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_ASK, .b = (uint64_t)ask->id, .p = ask};
  if (!ms_isolate_post(owner, mail)) {
    ms_free(mail);
    (void)ms_token_free(ask->token);
    return false;
  }
  prem_shielded_park(ask->token);
  (void)ms_token_free(ask->token);
  return true;
}

static bool prem_can_inline_cancel(const PremAsk *ask);
static bool prem_can_inline_on_cancel(const PremAsk *ask);
static bool prem_can_inline_drop(const PremAsk *ask);
static bool prem_always(const PremAsk *ask) {
  (void)ask;
  return true;
}
static void answer_done(PremAsk *a) { a->answer = ms_promise_done(a->id) ? 1 : 0; }
static void answer_watch(PremAsk *a) { a->answer = ms_promise_watch_outcome(a->id, (uint64_t)a->argument); }
static void answer_take(PremAsk *a) { a->answer = ms_promise_take(a->id, a->desc, a->out) ? 1 : 0; }
static void answer_cancel(PremAsk *a) { ms_promise_cancel(a->id); }
static void answer_limit(PremAsk *a) { ms_promise_limit(a->id, a->argument); }
static void answer_end(PremAsk *a) { a->answer = ms_promise_end(a->id) ? 1 : 0; }
static void answer_drop(PremAsk *a) { ms_promise_drop(a->id); }
static void answer_report(PremAsk *a) { a->text = ms_promise_fault_report(a->id); }
static void answer_probe(PremAsk *a) { a->answer = (int64_t)ms_promise_probe(a->id); }
static void answer_on_cancel(PremAsk *a) { ms_promise_on_cancel(a->id, a->argument); }
static void answer_run(PremAsk *a) { a->answer = ms_promise_run_inline(a->id) ? 1 : 0; }

static int64_t prem_simple(MsPromise id, void (*run)(PremAsk *), bool (*inline_ok)(const PremAsk *), int64_t argument,
                           int64_t gone) {
  PremAsk ask = {.id = id, .run = run, .inline_ok = inline_ok, .argument = argument, .answer = gone};
  return prem_ask_owner(&ask) ? ask.answer : gone;
}

bool ms_remote_done(MsPromise id) { return prem_simple(id, answer_done, NULL, 0, 1) != 0; }
void ms_remote_cancel(MsPromise id) { (void)prem_simple(id, answer_cancel, prem_can_inline_cancel, 0, 0); }
void ms_remote_limit(MsPromise id, int64_t timeout_ns) {
  (void)prem_simple(id, answer_limit, prem_always, timeout_ns, 0);
}
bool ms_remote_end(MsPromise id) { return prem_simple(id, answer_end, NULL, 0, 0) != 0; }
void ms_remote_drop(MsPromise id) { (void)prem_simple(id, answer_drop, prem_can_inline_drop, 0, 0); }
MsPromiseProbe ms_remote_probe(MsPromise id) {
  return (MsPromiseProbe)prem_simple(id, answer_probe, prem_always, 0, MS_PROMISE_GONE);
}
void ms_remote_on_cancel(MsPromise id, int64_t cancel) {
  (void)prem_simple(id, answer_on_cancel, prem_can_inline_on_cancel, cancel, 0);
}
bool ms_remote_run_inline(MsPromise id) { return prem_simple(id, answer_run, NULL, 0, 0) != 0; }

bool ms_remote_watch_post(MsPromise id, uint64_t token) {
  MsMail *const mail = ms_alloc(sizeof *mail);
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_WATCH, .b = (uint64_t)id, .c = token};
  if (!ms_isolate_post((uint32_t)((uint64_t)id >> ISOLATE_SHIFT), mail)) {
    ms_free(mail);
    return false;
  }
  return true;
}

bool ms_remote_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) {
  PremAsk ask = {.id = id, .run = answer_take, .inline_ok = prem_always, .desc = desc, .out = out};
  return prem_ask_owner(&ask) && ask.answer != 0;
}

MsFaultText ms_remote_fault_report(MsPromise id) {
  PremAsk ask = {.id = id, .run = answer_report, .inline_ok = prem_always};
  return prem_ask_owner(&ask) ? ask.text : (MsFaultText){0};
}

int64_t ms_remote_wait(MsPromise id, int64_t timeout_ns) {
  const int64_t deadline = timeout_ns >= 0 ? ms_sched_now() + timeout_ns : -1;
  for (;;) {
    const uint64_t watch = ms_token_new(MS_TOKEN_REMOTE);
    if (watch == 0) return MS_PROMISE_CLOSED;
    PremAsk ask = {.id = id,
                   .run = answer_watch,
                   .inline_ok = prem_always,
                   .argument = (int64_t)watch,
                   .answer = MS_PROMISE_CLOSED};
    if (!prem_ask_owner(&ask)) {
      (void)ms_token_free(watch);
      return MS_PROMISE_CLOSED;
    }
    if (ask.answer >= 0) {
      (void)ms_token_free(watch);
      return ask.answer;
    }
    uint64_t value = 0;
    uint32_t result = 0;
    const MsTokenStatus status = ms_token_park_at(watch, deadline, &value, &result);
    (void)ms_token_free(watch);
    if (status == MS_TOKEN_OK && result == MS_WAIT_CANCELLED) {
      (void)ms_remote_end(id);
      return MS_WAITER_CANCELLED;
    }
    if (status == MS_TOKEN_OK && result == MS_WAIT_TIMEOUT) {
      ms_remote_cancel(id);
      return MS_PROMISE_TIMEOUT;
    }
  }
}

static bool prem_can_inline_cancel(const PremAsk *ask) {
  const MsPromise id = ask->id;
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.hot.ptr[row].state != STATE_PENDING) return true;
  const Hot *const hot = &promise_table.hot.ptr[row];
  const Cold *const cold = &promise_table.cold.ptr[row];
  return (hot->flags & (FLAG_DEFERRED | FLAG_QUEUED)) == 0 && cold->retry == NULL &&
         (cold->closure != NULL || (hot->flags & FLAG_REMOTE) != 0);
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

static bool prem_can_inline_ask(const PremAsk *ask) {
  return !promise_is_foreign(ask->id) && ask->inline_ok != NULL && ask->inline_ok(ask);
}

static void prem_serve_entry(void *argument) {
  PremAsk *const ask = argument;
  const uint64_t token = ask->token;
  ask->run(ask);
  ms_token_post_remote(token, 0);
}

void ms_remote_serve(MsMail *mail) {
  PremAsk *const ask = mail->p;
  ms_free(mail);
  if (prem_can_inline_ask(ask)) {
    const uint64_t token = ask->token;
    ask->run(ask);
    ms_token_post_remote(token, 0);
    return;
  }
  MsTaskStatus status = MS_TASK_OK;
  if (ms_task_spawn(prem_serve_entry, ask, MS_SPAWN_DETACHED, 0, &status) == 0) ms_token_post_remote(ask->token, 0);
}

void ms_remote_watch(MsMail *mail) {
  ms_promise_watch((MsPromise)mail->b, mail->c);
  ms_free(mail);
}

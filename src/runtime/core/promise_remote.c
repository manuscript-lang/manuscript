/* Promise calls across isolates. See promise_remote.h. */
#include "runtime/core/promise_remote.h"

#include <string.h>

#include "base/alloc.h"
#include "runtime/core/cancel.h"
#include "runtime/core/isolate.h"
#include "runtime/core/promise_table.h"
#include "runtime/core/scheduler.h"

typedef enum AskOp {
  ASK_DONE = 1,
  ASK_OUTCOME,
  ASK_WATCH_OUTCOME,
  ASK_TAKE,
  ASK_CANCEL,
  ASK_LIMIT,
  ASK_END,
  ASK_DROP,
  ASK_REPORT,
  ASK_PROBE,
  ASK_ON_CANCEL,
  ASK_GROUPED,
  ASK_RUN,
  ASK_DRAIN,
} AskOp;

/* One question. The asker owns it and keeps it alive until the reply token is posted. */
typedef struct Ask {
  MsPromise id;
  AskOp op;
  int64_t argument;
  int64_t extra; /* a second argument: the grace of ASK_DRAIN */
  const MsTypeDesc *desc;
  uint8_t *out;
  int64_t answer;
  MsFaultText text;
  uint64_t token;
} Ask;

/* ---- the asker ---- */

static void shielded_park(uint64_t token) {
  uint64_t value = 0;
  uint32_t result = 0;
  ms_shield_enter();
  while (ms_token_park(token, -1, &value, &result) == MS_TOKEN_OK && result != 0) {
    /* an early wake (a stray cancel): the reply has not come yet */
  }
  ms_shield_exit();
}

/* Sends `ask` to the owner of its promise and waits for the answer; false when the owner is gone. */
static bool ask_owner(Ask *ask) {
  const uint32_t owner = (uint32_t)((uint64_t)ask->id >> 56);
  ask->token = ms_token_new(MS_TOKEN_REMOTE);
  if (ask->token == 0) {
    return false;
  }
  MsMail *const mail = ms_alloc(sizeof *mail);
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_ASK, .b = (uint64_t)ask->id, .p = ask};
  if (!ms_isolate_post(owner, mail)) {
    ms_free(mail);
    (void)ms_token_free(ask->token);
    return false;
  }
  shielded_park(ask->token);
  (void)ms_token_free(ask->token);
  return true;
}

static int64_t simple(MsPromise id, AskOp op, int64_t argument, int64_t gone) {
  Ask ask = {.id = id, .op = op, .argument = argument, .answer = gone};
  return ask_owner(&ask) ? ask.answer : gone;
}

bool ms_remote_done(MsPromise id) { return simple(id, ASK_DONE, 0, 1) != 0; }

void ms_remote_cancel(MsPromise id) { (void)simple(id, ASK_CANCEL, 0, 0); }

void ms_remote_limit(MsPromise id, int64_t timeout_ns) { (void)simple(id, ASK_LIMIT, timeout_ns, 0); }

bool ms_remote_end(MsPromise id) { return simple(id, ASK_END, 0, 0) != 0; }

void ms_remote_drop(MsPromise id) { (void)simple(id, ASK_DROP, 0, 0); }

MsPromiseProbe ms_remote_probe(MsPromise id) { return (MsPromiseProbe)simple(id, ASK_PROBE, 0, MS_PROMISE_GONE); }

void ms_remote_on_cancel(MsPromise id, int64_t cancel) { (void)simple(id, ASK_ON_CANCEL, cancel, 0); }

void ms_remote_set_grouped(MsPromise id, bool grouped) { (void)simple(id, ASK_GROUPED, grouped ? 1 : 0, 0); }

bool ms_remote_run_inline(MsPromise id) { return simple(id, ASK_RUN, 0, 0) != 0; }

void ms_remote_drain(MsPromise id, int64_t drain, int64_t grace_ns) {
  Ask ask = {.id = id, .op = ASK_DRAIN, .argument = drain, .extra = grace_ns};
  (void)ask_owner(&ask);
}

bool ms_remote_watch_post(MsPromise id, uint64_t token) {
  MsMail *const mail = ms_alloc(sizeof *mail);
  *mail = (MsMail){.kind = MS_MAIL_PROMISE, .a = MS_MAIL_WATCH, .b = (uint64_t)id, .c = token};
  if (!ms_isolate_post((uint32_t)((uint64_t)id >> 56), mail)) {
    ms_free(mail);
    return false;
  }
  return true;
}

bool ms_remote_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) {
  Ask ask = {.id = id, .op = ASK_TAKE, .desc = desc, .out = out};
  return ask_owner(&ask) && ask.answer != 0;
}

MsFaultText ms_remote_fault_report(MsPromise id) {
  Ask ask = {.id = id, .op = ASK_REPORT};
  if (!ask_owner(&ask)) {
    return (MsFaultText){0};
  }
  return ask.text;
}

/* Waits by checking outcome and registering a watch token in one mail round trip: `ask.token` is awaited shielded so
 * the stack Ask stays alive, while `watch` is awaited unshielded so timeouts and cancels end immediately. */
int64_t ms_remote_wait(MsPromise id, int64_t timeout_ns) {
  const int64_t deadline = timeout_ns >= 0 ? ms_sched_now() + timeout_ns : -1;
  for (;;) {
    const uint64_t watch = ms_token_new(MS_TOKEN_REMOTE);
    if (watch == 0) {
      return MS_PROMISE_CLOSED;
    }
    Ask ask = {.id = id, .op = ASK_WATCH_OUTCOME, .argument = (int64_t)watch, .answer = MS_PROMISE_CLOSED};
    if (!ask_owner(&ask)) {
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

/* ---- the owner ---- */

static void answer(Ask *ask) {
  switch (ask->op) {
  case ASK_DONE:
    ask->answer = ms_promise_done(ask->id) ? 1 : 0;
    break;
  case ASK_OUTCOME:
    ask->answer = ms_promise_outcome(ask->id);
    break;
  case ASK_WATCH_OUTCOME: {
    const int64_t code = ms_promise_outcome(ask->id);
    ask->answer = code;
    if (code < 0) {
      ms_promise_watch(ask->id, (uint64_t)ask->argument);
    }
    break;
  }
  case ASK_TAKE:
    ask->answer = ms_promise_take(ask->id, ask->desc, ask->out) ? 1 : 0;
    break;
  case ASK_CANCEL:
    ms_promise_cancel(ask->id);
    break;
  case ASK_LIMIT:
    ms_promise_limit(ask->id, ask->argument);
    break;
  case ASK_END:
    ask->answer = ms_promise_end(ask->id) ? 1 : 0;
    break;
  case ASK_DROP:
    ms_promise_drop(ask->id);
    break;
  case ASK_REPORT:
    ask->text = ms_promise_fault_report(ask->id);
    break;
  case ASK_PROBE:
    ask->answer = (int64_t)ms_promise_probe(ask->id);
    break;
  case ASK_ON_CANCEL:
    ms_promise_on_cancel(ask->id, ask->argument);
    break;
  case ASK_GROUPED:
    ms_promise_set_grouped(ask->id, ask->argument != 0);
    break;
  case ASK_RUN:
    ask->answer = ms_promise_run_inline(ask->id) ? 1 : 0;
    break;
  case ASK_DRAIN:
    ms_promise_drain(ask->id, ask->argument, ask->extra);
    break;
  }
}

static bool can_inline_cancel(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.hot.ptr[row].state != STATE_PENDING) {
    return true;
  }
  const Hot *const hot = &promise_table.hot.ptr[row];
  const Cold *const cold = &promise_table.cold.ptr[row];
  return (hot->flags & (FLAG_DEFERRED | FLAG_QUEUED)) == 0 && cold->retry == NULL &&
         (cold->closure != NULL || (hot->flags & FLAG_REMOTE) != 0);
}

static bool can_inline_drop(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return true;
  }
  if (!promise_row_settled((size_t)row)) {
    return false;
  }
  Cold *const cold = &promise_table.cold.ptr[row];
  if (promise_result_bytes(cold) == NULL || cold->desc == NULL) {
    return true;
  }
  const MsKind kind = (MsKind)cold->desc->kind;
  return kind <= MS_KIND_BOOL || kind == MS_KIND_POD || kind == MS_KIND_STRING || kind == MS_KIND_BYTES;
}

/* Operations provably guaranteed not to park, yield, or drop closures/resources run inline during mail drain instead
 * of spawning a detached task. */
static bool can_inline_ask(const Ask *ask) {
  if (promise_is_foreign(ask->id)) {
    return false;
  }
  switch (ask->op) {
  case ASK_OUTCOME:
  case ASK_WATCH_OUTCOME:
  case ASK_TAKE:
  case ASK_LIMIT:
  case ASK_REPORT:
  case ASK_PROBE:
  case ASK_GROUPED:
  case ASK_DRAIN:
    return true;
  case ASK_CANCEL:
    return can_inline_cancel(ask->id);
  case ASK_ON_CANCEL:
    return !ms_cancel_fired(ask->argument) || can_inline_cancel(ask->id);
  case ASK_DROP:
    return can_inline_drop(ask->id);
  case ASK_DONE:
  case ASK_END:
  case ASK_RUN:
    return false;
  }
  return false;
}

static void serve_entry(void *argument) {
  Ask *const ask = argument;
  const uint64_t token = ask->token;
  answer(ask);
  ms_token_post_remote(token, 0); /* the asker owns `ask` and frees it after this */
}

void ms_remote_serve(MsMail *mail) {
  Ask *const ask = mail->p;
  ms_free(mail);
  if (can_inline_ask(ask)) {
    const uint64_t token = ask->token;
    answer(ask);
    ms_token_post_remote(token, 0);
    return;
  }
  MsTaskStatus status = MS_TASK_OK;
  if (ms_task_spawn(serve_entry, ask, MS_SPAWN_DETACHED, 0, &status) == 0) {
    ms_token_post_remote(ask->token, 0); /* no stack: answer with the defaults the asker preset */
  }
}

void ms_remote_watch(MsMail *mail) {
  ms_promise_watch((MsPromise)mail->b, mail->c);
  ms_free(mail);
}

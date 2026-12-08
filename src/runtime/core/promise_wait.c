/* promise_wait.c: waiting on promises, timers, descriptors, work-stealing, and exported promise ABI. */
#include "runtime/core/promise_table.h"

#include "runtime/core/fault.h"
#include "runtime/core/fault_abi.h"
#include "runtime/core/isolate.h"

/* ---- waiting ---- */

static int64_t pwait_outcome(size_t row) {
  const Hot *const hot = &promise_table.hot.ptr[row];
  switch (hot->state) {
  case STATE_OK:
    return MS_PROMISE_OK;
  case STATE_ERROR:
    return MS_PROMISE_ERROR;
  case STATE_FAILED:
    return MS_PROMISE_FAILED;
  case STATE_CANCELLED:
    return (hot->flags & FLAG_TIMED_OUT) != 0 ? MS_PROMISE_TIMEOUT : MS_PROMISE_CANCELLED;
  case STATE_TAKEN:
    return MS_PROMISE_CLOSED;
  default:
    return -1;
  }
}

static int64_t pwait_earliest(int64_t a, int64_t b) { return a < b ? a : b; }

void ms_promise_watch(MsPromise id, uint64_t token) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.hot.ptr[row].state != STATE_PENDING) {
    ms_token_post_remote(token, 0);
    return;
  }
  watch_list_push(&promise_table.watches, (Watch){(uint32_t)row, promise_table.hot.ptr[row].generation, token});
  promise_table.hot.ptr[row].flags |= FLAG_WATCHED;
}

int64_t ms_promise_watch_outcome(MsPromise id, uint64_t token) {
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return MS_PROMISE_CLOSED;
  }
  const int64_t code = pwait_outcome((size_t)row);
  if (code >= 0) {
    return code;
  }
  watch_list_push(&promise_table.watches, (Watch){(uint32_t)row, promise_table.hot.ptr[row].generation, token});
  promise_table.hot.ptr[row].flags |= FLAG_WATCHED;
  return -1;
}

static inline MS_ALWAYS_INLINE int64_t pwait_wait_row(MsPromise id, int64_t timeout_ns, ptrdiff_t *settled) {
  *settled = -1;
  if (promise_is_foreign(id)) {
    return ms_remote_wait(id, timeout_ns);
  }
  const ptrdiff_t first = promise_row_of(id);
  if (first < 0) {
    return MS_PROMISE_CLOSED;
  }
  const int64_t asked = timeout_ns >= 0 ? ms_sched_now() + timeout_ns : NO_TIME;
  int64_t deadline = pwait_earliest(asked, pwait_earliest(promise_table.cold.ptr[first].limit, ms_task_defer_deadline()));
  ptrdiff_t row = promise_run_row(id, (size_t)first, deadline);
  for (;; row = promise_row_of(id)) {
    if (row < 0) {
      return MS_PROMISE_CLOSED;
    }
    const int64_t code = pwait_outcome((size_t)row);
    if (code >= 0) {
      *settled = row;
      return code;
    }
    const uint32_t woke = promise_park_on(id, deadline == NO_TIME ? -1 : deadline);
    if (woke == MS_WAIT_CANCELLED) {
      (void)ms_promise_end(id);
      return MS_WAITER_CANCELLED;
    }
    const ptrdiff_t after = promise_row_of(id);
    if (after < 0) {
      return MS_PROMISE_CLOSED;
    }
    const int64_t done = pwait_outcome((size_t)after);
    if (done >= 0) {
      *settled = after;
      return done;
    }
    if (woke == MS_WAIT_TIMEOUT) {
      const int64_t limit = promise_table.cold.ptr[after].limit;
      if (limit != NO_TIME && limit <= ms_sched_now()) {
        promise_timer_fire((uint64_t)id, limit);
        deadline = asked;
        continue;
      }
      promise_request_cancel(id);
      return MS_PROMISE_TIMEOUT;
    }
  }
}

int64_t ms_promise_wait(MsPromise id, int64_t timeout_ns) {
  ptrdiff_t settled = -1;
  return pwait_wait_row(id, timeout_ns, &settled);
}

MS_ALWAYS_INLINE int64_t ms_promise_result(MsPromise id, const MsTypeDesc *desc, uint8_t *out, bool *taken) {
  ptrdiff_t settled = -1;
  const int64_t code = pwait_wait_row(id, -1, &settled);
  *taken = false;
  if (code == MS_PROMISE_OK) {
    *taken = settled >= 0 ? promise_take_row((size_t)settled, desc, out) : ms_promise_take(id, desc, out);
  }
  return code;
}

bool ms_promise_done(MsPromise id) {
  if (promise_is_foreign(id)) {
    return ms_remote_done(id);
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return true;
  }
  const bool elsewhere = (promise_table.hot.ptr[row].flags & (FLAG_QUEUED | FLAG_REMOTE)) != 0;
  if (promise_table.hot.ptr[row].state == STATE_PENDING && (promise_table.cold.ptr[row].closure != NULL || elsewhere)) {
    ms_task_yield();
  }
  const ptrdiff_t after = promise_row_of(id);
  return after < 0 || promise_table.hot.ptr[after].state != STATE_PENDING;
}

MsPromiseProbe ms_promise_probe(MsPromise id) {
  if (promise_is_foreign(id)) {
    return ms_remote_probe(id);
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return MS_PROMISE_GONE;
  }
  const uint8_t state = promise_table.hot.ptr[row].state;
  if (state == STATE_PENDING) {
    return MS_PROMISE_PENDING;
  }
  return promise_ended_without_value(state) ? MS_PROMISE_FAILED_PROBE : MS_PROMISE_DONE_PROBE;
}

bool ms_promise_is_foreign(MsPromise id) { return promise_is_foreign(id); }

bool ms_promise_completes_elsewhere(MsPromise id) {
  if (promise_is_foreign(id)) {
    return true;
  }
  const ptrdiff_t row = promise_row_of(id);
  return row >= 0 && promise_table.hot.ptr[row].state == STATE_PENDING &&
         (promise_table.hot.ptr[row].flags & FLAG_REMOTE_WAKE) != 0;
}

void ms_promise_set_grouped(MsPromise id, bool grouped) {
  if (promise_is_foreign(id)) {
    ms_remote_set_grouped(id, grouped);
    return;
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0) {
    return;
  }
  if (grouped) {
    promise_table.hot.ptr[row].flags |= FLAG_GROUPED;
  } else {
    promise_table.hot.ptr[row].flags &= (uint16_t)~FLAG_GROUPED;
  }
}

bool ms_promise_run_inline(MsPromise id) {
  if (promise_is_foreign(id)) {
    return ms_remote_run_inline(id);
  }
  const ptrdiff_t row = promise_row_of(id);
  if (row < 0 || promise_table.hot.ptr[row].state != STATE_PENDING ||
      (promise_table.hot.ptr[row].flags & FLAG_DEFERRED) == 0) {
    return false;
  }
  return promise_run_deferred(id, NO_TIME, true);
}

/* ---- waiting for any ---- */

static ptrdiff_t pwait_first_done(const MsPromise *ids, size_t count) {
  for (size_t at = 0; at < count; at++) {
    if (promise_is_foreign(ids[at])) {
      if (ms_remote_probe(ids[at]) != MS_PROMISE_PENDING) {
        return (ptrdiff_t)at;
      }
      continue;
    }
    const ptrdiff_t row = promise_row_of(ids[at]);
    if (row < 0 || promise_table.hot.ptr[row].state != STATE_PENDING) {
      return (ptrdiff_t)at;
    }
  }
  return -1;
}

static bool pwait_set_tokens(const MsPromise *ids, size_t count, uint64_t from, uint64_t to) {
  for (size_t at = 0; at < count; at++) {
    if (promise_is_foreign(ids[at])) {
      continue;
    }
    const ptrdiff_t row = promise_row_of(ids[at]);
    if (row < 0) {
      continue;
    }
    if (to != 0 && promise_table.hot.ptr[row].token != 0) {
      (void)pwait_set_tokens(ids, at, to, 0);
      promise_fail("another task is already waiting on this promise");
      return false;
    }
    if (to != 0 || promise_table.hot.ptr[row].token == from) {
      promise_table.hot.ptr[row].token = to;
    }
  }
  return true;
}

static bool pwait_is_queued(MsPromise id) {
  const ptrdiff_t row = promise_row_of(id);
  return row >= 0 && (promise_table.hot.ptr[row].flags & FLAG_QUEUED) != 0;
}

static bool pwait_any_foreign(const MsPromise *ids, size_t count) {
  for (size_t at = 0; at < count; at++) {
    if (promise_is_foreign(ids[at])) {
      return true;
    }
  }
  return false;
}

int64_t ms_promise_wait_any(const MsPromise *ids, size_t count, int64_t timeout_ns) {
  const bool mixed = pwait_any_foreign(ids, count);
  int64_t deadline = timeout_ns >= 0 ? ms_sched_now() + timeout_ns : NO_TIME;
  deadline = pwait_earliest(deadline, ms_task_defer_deadline());
  ptrdiff_t done = pwait_first_done(ids, count);
  if (done < 0) {
    for (size_t at = 0; at < count && done < 0; at++) {
      const bool ran = mixed
                           ? (promise_is_foreign(ids[at]) ? ms_remote_run_inline(ids[at])
                                                          : promise_run_deferred(ids[at], deadline, false))
                           : (!pwait_is_queued(ids[at]) && promise_run_deferred(ids[at], deadline, false));
      if (ran) {
        done = pwait_first_done(ids, count);
      }
    }
    if (done < 0) {
      done = pwait_first_done(ids, count);
    }
  }
  for (;;) {
    if (done >= 0) {
      return done;
    }
    bool elsewhere = mixed;
    for (size_t at = 0; !elsewhere && at < count; at++) {
      elsewhere = ms_promise_completes_elsewhere(ids[at]);
    }
    const uint64_t token = ms_token_new(elsewhere ? MS_TOKEN_REMOTE : 0);
    if (token == 0) {
      promise_fail("out of wait tokens");
      return 0;
    }
    if (!pwait_set_tokens(ids, count, 0, token)) {
      (void)ms_token_free(token);
      return 0;
    }
    for (size_t at = 0; mixed && at < count; at++) {
      if (promise_is_foreign(ids[at])) {
        (void)ms_remote_watch_post(ids[at], token);
      }
    }
    uint64_t value = 0;
    uint32_t result = 0;
    (void)ms_token_park_at(token, deadline == NO_TIME ? -1 : deadline, &value, &result);
    (void)pwait_set_tokens(ids, count, token, 0);
    (void)ms_token_free(token);
    if (result == MS_WAIT_CANCELLED) {
      return MS_WAITER_CANCELLED;
    }
    done = pwait_first_done(ids, count);
    if (done < 0 && result == MS_WAIT_TIMEOUT) {
      return -1;
    }
  }
}

/* ---- sleeps, limits & descriptors ---- */

MsPromise ms_promise_sleep(int64_t ns) {
  const MsPromise id = ms_promise_new();
  const size_t row = promise_new_row(id);
  const int64_t at = ms_sched_now() + (ns > 0 ? ns : 0);
  promise_table.cold.ptr[row].deadline = at;
  ms_sched_arm((uint64_t)id, at);
  return id;
}

static void pwait_readiness_timed_out(MsPromise id, size_t row) {
  promise_leave_fd(id, row);
  MsPromiseRetry retry = promise_table.cold.ptr[row].retry;
  promise_table.cold.ptr[row].retry = NULL;
  if (retry != NULL) {
    (void)retry(id, promise_table.cold.ptr[row].retry_state, MS_WAIT_TIMEOUT);
  }
  const ptrdiff_t again = promise_row_of(id);
  if (again >= 0 && promise_table.hot.ptr[again].state == STATE_PENDING) {
    ms_promise_io_done_int(id, MS_WAIT_TIMEOUT);
  }
}

enum { PWAIT_POLL_INTERVAL_NS = 2 * 1000 * 1000 };

static void pwait_poll_arm(MsPromise id, Cold *cold) {
  const int64_t at = ms_sched_now() + PWAIT_POLL_INTERVAL_NS;
  cold->deadline = at;
  ms_sched_arm((uint64_t)id, at);
}

static void pwait_poll_again(MsPromise id, size_t row) {
  Cold *cold = &promise_table.cold.ptr[row];
  const MsPromiseRetry retry = cold->retry;
  if (retry(id, cold->retry_state, cold->events & (MS_WAIT_READ | MS_WAIT_WRITE))) {
    const ptrdiff_t done = promise_row_of(id);
    if (done >= 0) {
      promise_table.cold.ptr[done].retry = NULL;
    }
    return;
  }
  const ptrdiff_t again = promise_row_of(id);
  if (again >= 0 && promise_table.hot.ptr[again].state == STATE_PENDING) {
    pwait_poll_arm(id, &promise_table.cold.ptr[again]);
  }
}

bool promise_timer_live(uint64_t id, int64_t deadline) {
  const ptrdiff_t row = promise_row_of((MsPromise)id);
  return row >= 0 && promise_table.hot.ptr[row].state == STATE_PENDING &&
         (promise_table.cold.ptr[row].deadline == deadline || promise_table.cold.ptr[row].limit == deadline);
}

void promise_timer_fire(uint64_t id, int64_t deadline) {
  const MsPromise promise = (MsPromise)id;
  ptrdiff_t row = promise_row_of(promise);
  if (row >= 0 && promise_table.cold.ptr[row].limit == deadline) {
    promise_table.hot.ptr[row].flags |= FLAG_TIMED_OUT;
    promise_table.cold.ptr[row].limit = NO_TIME;
    promise_stop(promise);
    row = promise_row_of(promise);
  }
  if (row >= 0 && promise_table.hot.ptr[row].state == STATE_PENDING && promise_table.cold.ptr[row].deadline == deadline) {
    promise_table.cold.ptr[row].deadline = NO_TIME;
    if (promise_table.cold.ptr[row].fd >= 0) {
      pwait_readiness_timed_out(promise, (size_t)row);
    } else if (promise_table.cold.ptr[row].retry != NULL) {
      pwait_poll_again(promise, (size_t)row);
    } else {
      ms_promise_io_done_unit(promise);
    }
  }
}

bool ms_promise_io_on_ready(MsPromise id, int fd, uint32_t events, int64_t timeout_ns, MsPromiseRetry retry,
                            uintptr_t state) {
  const ptrdiff_t found = promise_row_of(id);
  if (found < 0) {
    return false;
  }
  const int armed = ms_sched_fd_wait_begin((uint64_t)id, fd, events);
  if (armed == MS_POLL_FAILED) {
    return false;
  }
  if (armed == MS_POLL_ALWAYS) {
    if (retry(id, state, events & (MS_WAIT_READ | MS_WAIT_WRITE))) {
      return true;
    }
    const ptrdiff_t again = promise_row_of(id);
    if (again >= 0 && promise_table.hot.ptr[again].state == STATE_PENDING) {
      Cold *const polled = &promise_table.cold.ptr[again];
      polled->fd = -1;
      polled->events = events;
      polled->retry = retry;
      polled->retry_state = state;
      pwait_poll_arm(id, polled);
    }
    return true;
  }
  Cold *const cold = &promise_table.cold.ptr[found];
  cold->fd = fd;
  cold->events = events;
  cold->retry = retry;
  cold->retry_state = state;
  if (timeout_ns >= 0) {
    const int64_t at = ms_sched_now() + timeout_ns;
    cold->deadline = at;
    ms_sched_arm((uint64_t)id, at);
  }
  return true;
}

bool promise_fd_ready(uint64_t id, uint32_t bits) {
  const MsPromise promise = (MsPromise)id;
  ptrdiff_t found = promise_row_of(promise);
  if (found < 0 || promise_table.hot.ptr[found].state != STATE_PENDING) {
    return true;
  }
  const uint32_t wanted = bits & (promise_table.cold.ptr[found].events | MS_WAIT_HUP);
  if (wanted == 0) {
    return false;
  }
  const MsPromiseRetry retry = promise_table.cold.ptr[found].retry;
  if (retry != NULL && !retry(promise, promise_table.cold.ptr[found].retry_state, wanted)) {
    return false;
  }
  found = promise_row_of(promise);
  if (found >= 0) {
    promise_table.cold.ptr[found].fd = -1;
    promise_table.cold.ptr[found].retry = NULL;
  }
  if (retry == NULL) {
    ms_promise_io_done_int(promise, wanted);
  }
  return true;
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
  if (self < MS_MAX_ISOLATES && bound <= self) {
    bound = self + 1;
  }
  return bound;
}

static bool pwait_queues_hold_work(uint32_t self) {
  const uint32_t bound = pwait_scan_bound(self);
  for (uint32_t other = 0; other < bound; other++) {
    if ((other == self || ms_isolate_live(other)) && ms_queue_length(other) != 0) {
      return true;
    }
  }
  return false;
}

bool promise_idle_work(int64_t *wait_ns) {
  const uint32_t self = ms_sched()->isolate;
  *wait_ns = -1;
  const size_t own_len = ms_queue_length(self);
  if (ms_workers_limit() <= 1 && own_len == 0) {
    return false;
  }
  const int64_t now = ms_sched_now();
  int64_t wait = -1;
  if (own_len != 0 && ms_workers_own_beat(own_len) == 0) {
    uint64_t id = 0;
    void *work = NULL;
    int64_t oldest = INT64_MAX;
    if (ms_queue_steal(self, now, 0, &id, &work, &oldest)) {
      if (promise_run_own((MsPromise)id)) {
        pwait_look_stop();
        if (pwait_queues_hold_work(self)) {
          ms_workers_nudge_next();
        }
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
    if ((!own && !ms_isolate_live(other)) || len == 0) {
      continue;
    }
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
          if (rem > 1) {
            ms_workers_nudge_next();
          }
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
    if (nudged) {
      pwait_look_start();
    }
    if (!pwait_look.on) {
      return false;
    }
    pwait_look.empty++;
    if (pwait_look.empty > MS_WORKER_EMPTY_LOOKS) {
      pwait_look_stop();
      if (!pwait_queues_hold_work(self)) {
        return false;
      }
      pwait_look_start();
    }
    wait = pwait_look.rest_ns;
    pwait_look.rest_ns = pwait_look.rest_ns * 2 < MS_WORKER_LOOK_MAX_NS ? pwait_look.rest_ns * 2 : MS_WORKER_LOOK_MAX_NS;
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
  if (ms_workers_limit() > 1) {
    return;
  }
  const uint32_t self = ms_sched()->isolate;
  uint64_t id = 0;
  void *work = NULL;
  while (ms_queue_steal(self, 0, -1, &id, &work, NULL)) {
    (void)promise_run_own((MsPromise)id);
  }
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
    if ((!own && !ms_isolate_live(other)) || len == 0) {
      continue;
    }
    if (now == 0) {
      now = ms_sched_now();
    }
    if (ms_queue_due(other, now, own ? ms_workers_own_beat(len) : MS_WORKER_BEAT_NS)) {
      return true;
    }
  }
  return false;
}

/* ---- exported promise/group/cancel ABI ---- */

static int64_t pabi_end_wait(int64_t answer) {
  if (answer != MS_WAITER_CANCELLED) {
    return answer;
  }
  ms_cancel_deliver();
  return -1;
}

void msrt_cancel_fire(int64_t id) { ms_cancel_fire(id); }
uint8_t msrt_cancel_fired(int64_t id) { return ms_cancel_fired(id) ? 1 : 0; }
void msrt_cancel_free(int64_t id) { ms_cancel_free(id); }
int64_t msrt_cancel_new(void) { return ms_cancel_new(); }

void msrt_group_free(int64_t group) { ms_group_free(group); }
int64_t msrt_group_new(void) { return ms_group_new(); }
int64_t msrt_group_next(int64_t group) { return pabi_end_wait(ms_group_next(group)); }
int64_t msrt_group_poll(int64_t group) { return ms_group_poll(group); }

int64_t msrt_group_join(int64_t group, const MsList *ids, int64_t from) {
  return ms_group_join(group, (const MsPromise *)(const void *)ids->ptr, ids->len, (size_t)from);
}

void msrt_promise_cancel(int64_t id) { ms_promise_cancel(id); }
int64_t msrt_promise_defer(MsObj *work) { return ms_promise_defer(work); }
uint8_t msrt_promise_done(int64_t id) { return ms_promise_done(id) ? 1 : 0; }
void msrt_promise_drop(int64_t id) { ms_promise_drop(id); }
uint8_t msrt_promise_close(int64_t id) { return ms_promise_close(id) ? 1 : 0; }

void msrt_promise_fault_report(int64_t id, MsString *out) {
  MsFaultText report = ms_promise_fault_report(id);
  *out = ms_string_from_span(ms_span_of(report.bytes, report.length));
  ms_fault_text_free(&report);
}

void msrt_promise_limit(int64_t id, int64_t timeout_ns) { ms_promise_limit(id, timeout_ns); }
void msrt_promise_on_cancel(int64_t id, int64_t cancel) { ms_promise_on_cancel(id, cancel); }

void msrt_promise_put(int64_t id, uint8_t *value, const MsTypeDesc *d, int64_t failed) {
  ms_promise_put(id, value, d, failed != 0);
}

int64_t msrt_promise_run_watched(int64_t id, int64_t group, const MsList *ids, int64_t from) {
  return ms_promise_run_watched(id, group, (const MsPromise *)(const void *)ids->ptr, ids->len, (size_t)from);
}

int64_t msrt_promise_sleep(int64_t ns) { return ms_promise_sleep(ns); }
int64_t msrt_promise_start(MsObj *work, const MsString *site) { return ms_promise_start(work, site); }
int64_t msrt_promise_start_here(MsObj *work, const MsString *site) { return ms_promise_start_here(work, site); }
int64_t msrt_promise_start_idle(MsObj *work, const MsString *site) { return ms_promise_start_idle(work, site); }
int64_t msrt_promise_start_spread(MsObj *work, const MsString *site) { return ms_promise_start_spread(work, site); }
uint8_t msrt_promise_take(int64_t id, const MsTypeDesc *d, uint8_t *out) { return ms_promise_take(id, d, out) ? 1 : 0; }
int64_t msrt_promise_wait(int64_t id, int64_t timeout_ns) { return pabi_end_wait(ms_promise_wait(id, timeout_ns)); }

uint8_t msrt_promise_result(int64_t id, const MsTypeDesc *d, uint8_t *out) {
  bool taken = false;
  (void)pabi_end_wait(ms_promise_result(id, d, out, &taken));
  return taken ? 1 : 0;
}

int64_t msrt_promise_wait_any(const MsList *ids, int64_t timeout_ns) {
  return pabi_end_wait(ms_promise_wait_any((const MsPromise *)(const void *)ids->ptr, ids->len, timeout_ns));
}

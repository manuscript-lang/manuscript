/* park.c: waiting on descriptors/timers/tokens, timer binary heaps, and idle loop. */
#include "runtime/core/scheduler.h"
#include "runtime/io/io.h"

#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/isolate.h"
#include "runtime/core/unwind.h"
#include "runtime/sys/spin.h"

enum {
  PRK_READY_BATCH = 64,
  PRK_MIN_TIMER_LIMIT = 1024,
  PRK_IDLE_TRIM_WARM = 256,
};

#define PRK_WORD_TASK MS_WAIT_WORD_TASK
#define PRK_UNPOLLED_RETRY_NS \
  (INT64_C(2) * 1000 * 1000) /* how long a stream waits before retrying an unpolled descriptor */

static const char prk_deadlock_message[] =
    "deadlock: every task is waiting and nothing can wake them; a wait has no matching completion, timer, "
    "I/O or cancellation";

/* ---- timer heap ---- */

static bool prk_earlier(MsTimer a, MsTimer b) {
  return a.deadline < b.deadline || (a.deadline == b.deadline && a.handle < b.handle);
}

static void prk_sift_up(MsTimerList *heap, size_t index) {
  MsTimer *const items = heap->ptr;
  const MsTimer moving = items[index];
  while (index > 0) {
    const size_t parent = (index - 1) / 2;
    if (!prk_earlier(moving, items[parent])) break;
    items[index] = items[parent];
    index = parent;
  }
  items[index] = moving;
}

static void prk_sift_down(MsTimerList *heap, size_t index) {
  MsTimer *const items = heap->ptr;
  const MsTimer moving = items[index];
  for (;;) {
    size_t child = 2 * index + 1;
    if (child >= heap->len) break;
    if (child + 1 < heap->len && prk_earlier(items[child + 1], items[child])) child++;
    if (!prk_earlier(items[child], moving)) break;
    items[index] = items[child];
    index = child;
  }
  items[index] = moving;
}

void ms_timers_push(MsTimers *timers, MsTimer timer) {
  ms_timer_list_push(&timers->heap, timer);
  prk_sift_up(&timers->heap, timers->heap.len - 1);
}

bool ms_timers_peek(const MsTimers *timers, MsTimer *out) { return ms_timer_list_get(&timers->heap, 0, out); }

void ms_timers_pop(MsTimers *timers) {
  MsTimerList *const heap = &timers->heap;
  MsTimer last;
  if (!ms_timer_list_pop(heap, &last) || heap->len == 0) return;
  heap->ptr[0] = last;
  prk_sift_down(heap, 0);
}

void ms_timers_retain(MsTimers *timers, bool (*keep)(void *context, MsTimer timer), void *context) {
  MsTimerList *const heap = &timers->heap;
  size_t kept = 0;
  for (size_t i = 0; i < heap->len; i++)
    if (keep(context, heap->ptr[i])) heap->ptr[kept++] = heap->ptr[i];
  ms_timer_list_truncate(heap, kept);
  for (size_t i = kept / 2; i > 0; i--) prk_sift_down(heap, i - 1);
}

void ms_timers_free(MsTimers *timers) { ms_timer_list_free(&timers->heap); }

/* ---- waiter nodes & descriptors ---- */

static MsNode prk_node_alloc(MsSched *sched) {
  if (sched->waiter_free != 0) {
    const MsNode node = sched->waiter_free;
    sched->waiter_free = sched->waiters.ptr[node - 1].next;
    return node;
  }
  ms_waiter_list_push(&sched->waiters, (MsWaiter){0});
  return (MsNode)sched->waiters.len;
}

static void prk_node_free(MsSched *sched, MsNode node) {
  sched->waiters.ptr[node - 1].next = sched->waiter_free;
  sched->waiter_free = node;
}

static MsFdQueue *prk_queue_of(MsSched *sched, int fd) {
  const size_t index = (size_t)fd;
  while (index >= sched->fd_queues.len) ms_fd_queue_list_push(&sched->fd_queues, (MsFdQueue){0});
  return &sched->fd_queues.ptr[index];
}

static void prk_append_node(MsSched *sched, MsFdQueue *queue, MsNode node) {
  MsWaiter *const waiter = &sched->waiters.ptr[node - 1];
  waiter->next = 0;
  waiter->prev = queue->newest;
  if (queue->newest != 0)
    sched->waiters.ptr[queue->newest - 1].next = node;
  else
    queue->oldest = node;
  queue->newest = node;
}

static void prk_unlink_node(MsSched *sched, MsFdQueue *queue, MsNode node) {
  const MsWaiter waiter = sched->waiters.ptr[node - 1];
  if (waiter.prev != 0)
    sched->waiters.ptr[waiter.prev - 1].next = waiter.next;
  else
    queue->oldest = waiter.next;
  if (waiter.next != 0)
    sched->waiters.ptr[waiter.next - 1].prev = waiter.prev;
  else
    queue->newest = waiter.prev;
}

static uint32_t prk_combined_events(const MsSched *sched, const MsFdQueue *queue, uint32_t asked) {
  for (MsNode node = queue->oldest; node != 0; node = sched->waiters.ptr[node - 1].next) {
    const uint32_t other = sched->waiters.ptr[node - 1].events;
    asked = ((asked | other) & ~MS_WAIT_EDGE) | (asked & other & MS_WAIT_EDGE);
  }
  return asked;
}

void ms_park_rearm(MsSched *sched, int fd) {
  const MsFdQueue *const queue = &sched->fd_queues.ptr[fd];
  uint32_t asked = 0;
  uint32_t edge = MS_WAIT_EDGE;
  for (MsNode node = queue->oldest; node != 0; node = sched->waiters.ptr[node - 1].next) {
    const uint32_t events = sched->waiters.ptr[node - 1].events;
    if (events != 0) {
      asked |= events & (MS_WAIT_READ | MS_WAIT_WRITE);
      edge &= events;
    }
  }
  (void)ms_io_watch(fd, (asked != 0 ? asked : MS_WAIT_READ) | edge);
}

bool ms_park_watch(MsSched *sched, MsTask *task, int fd, uint32_t events, bool *ready_now) {
  MsFdQueue *const queue = prk_queue_of(sched, fd);
  *ready_now = false;
  const MsIoWatch armed = ms_io_watch(fd, prk_combined_events(sched, queue, events));
  if (armed == MS_IO_WATCH_ALWAYS) {
    *ready_now = true;
    return true;
  }
  if (armed != MS_IO_WATCH_ARMED) return false;
  const MsNode node = prk_node_alloc(sched);
  sched->waiters.ptr[node - 1] = (MsWaiter){.owner = task->handle, .events = events, .fd = fd};
  prk_append_node(sched, queue, node);
  task->wait_node = node;
  task->wait_fd = fd;
  task->wait_events = events;
  sched->fd_waiting++;
  return true;
}

static void prk_leave_node(MsSched *sched, int fd, MsNode node) {
  MsFdQueue *const queue = &sched->fd_queues.ptr[fd];
  prk_unlink_node(sched, queue, node);
  prk_node_free(sched, node);
  sched->fd_waiting--;
  if (queue->oldest == 0)
    ms_io_unwatch(fd);
  else
    ms_park_rearm(sched, fd);
}

void ms_park_wake(MsSched *sched, MsTask *task, uint32_t result) {
  if (task->state != MS_STATE_WAITING) return;
  if (task->wait_fd >= 0) {
    prk_leave_node(sched, task->wait_fd, task->wait_node);
    task->wait_node = 0;
    task->wait_fd = -1;
  }
  ms_token_abandon(sched, task);
  task->deadline = MS_NO_DEADLINE;
  task->wait_result = result;
  task->state = MS_STATE_READY;
  ms_task_enqueue(sched, task);
}

/* ---- timers & expiration ---- */

typedef struct PrkTimerCheck {
  const MsSched *sched;
  const MsTimer *fresh; /* the timer being armed, live although its owner's state is not yet written; or NULL */
} PrkTimerCheck;

static bool prk_timer_live(void *context, MsTimer timer) {
  const PrkTimerCheck *const check = context;
  const MsTimer *const fresh = check->fresh;
  if (fresh != NULL && timer.handle == fresh->handle && timer.deadline == fresh->deadline && timer.kind == fresh->kind)
    return true;
  if (timer.kind == MS_TIMER_PROMISE) return promise_timer_live(timer.handle, timer.deadline);
  const MsTask *const task = ms_task_lookup(check->sched, timer.handle);
  if (timer.kind == MS_TIMER_KILL)
    return task != NULL && task->state != MS_STATE_DONE && task->kill_at == timer.deadline;
  return task != NULL && task->state == MS_STATE_WAITING && task->deadline == timer.deadline;
}

static void prk_arm_timer(MsSched *sched, MsTimer timer) {
  ms_timers_push(&sched->timers, timer);
  if (sched->timers.heap.len > sched->timer_limit) {
    PrkTimerCheck check = {.sched = sched, .fresh = &timer};
    ms_timers_retain(&sched->timers, prk_timer_live, &check);
    const size_t doubled = sched->timers.heap.len * 2;
    sched->timer_limit = doubled > PRK_MIN_TIMER_LIMIT ? doubled : PRK_MIN_TIMER_LIMIT;
  }
}

void ms_park_set_deadline(MsSched *sched, MsTask *task, int64_t at_ns) {
  task->deadline = MS_NO_DEADLINE;
  int64_t at = at_ns < 0 ? MS_NO_DEADLINE : at_ns;
  if (!ms_task_shielded(task) && task->read_limit < at) at = task->read_limit;
  if (!ms_task_shielded(task) && task->defer_at != 0 && task->defer_at < at) at = task->defer_at;
  if (at == MS_NO_DEADLINE) return;
  task->deadline = at;
  prk_arm_timer(sched, (MsTimer){.deadline = at, .handle = task->handle, .kind = MS_TIMER_WAKE});
}

void ms_park_arm_kill(MsSched *sched, MsTask *task, int64_t at_ns) {
  task->kill_at = at_ns;
  prk_arm_timer(sched, (MsTimer){.deadline = at_ns, .handle = task->handle, .kind = MS_TIMER_KILL});
}

void ms_sched_arm(uint64_t id, int64_t at_ns) {
  prk_arm_timer(ms_sched(), (MsTimer){.deadline = at_ns, .handle = id, .kind = MS_TIMER_PROMISE});
}

void ms_park_expire(MsSched *sched, int64_t now) {
  MsTimer due = {0};
  PrkTimerCheck check = {.sched = sched, .fresh = NULL};
  while (ms_timers_peek(&sched->timers, &due) && due.deadline <= now) {
    ms_timers_pop(&sched->timers);
    if (!prk_timer_live(&check, due)) continue;
    if (due.kind == MS_TIMER_PROMISE)
      promise_timer_fire(due.handle, due.deadline);
    else if (due.kind == MS_TIMER_KILL)
      ms_task_cancel(due.handle);
    else
      ms_park_wake(sched, ms_task_lookup(sched, due.handle), MS_WAIT_TIMEOUT);
  }
}

/* ---- cancellation & polling ---- */

static bool prk_cancellable(const MsTask *task) {
  return task != NULL && task->state == MS_STATE_WAITING && !ms_task_shielded(task);
}

bool ms_park_cancel_all(MsSched *sched) {
  bool woke = false;
  if (prk_cancellable(sched->main_task)) {
    ms_park_wake(sched, sched->main_task, MS_WAIT_CANCELLED);
    woke = true;
  }
  for (size_t i = 0; i < sched->slots.len; i++) {
    MsTask *const task = sched->slots.ptr[i].task;
    if (prk_cancellable(task)) {
      ms_park_wake(sched, task, MS_WAIT_CANCELLED);
      woke = true;
    }
  }
  return woke;
}

static void prk_deliver(MsSched *sched, int fd, uint32_t bits) {
  MsNode node = sched->fd_queues.ptr[fd].oldest;
  while (node != 0) {
    const MsWaiter waiter = sched->waiters.ptr[node - 1];
    node = waiter.next;
    MsTask *const task = ms_task_lookup(sched, waiter.owner);
    if (task != NULL) {
      const uint32_t woken = bits & (task->wait_events | MS_WAIT_HUP);
      if (woken != 0) ms_park_wake(sched, task, woken);
    }
  }
  if (sched->fd_queues.ptr[fd].oldest != 0) ms_park_rearm(sched, fd);
}

typedef struct PrkPoll {
  MsSched *sched;
  int64_t timeout_ns;
} PrkPoll;

static void prk_poll_here(void *argument) {
  const PrkPoll *const poll = argument;
  MsSched *const sched = poll->sched;
  MsIoReady ready[PRK_READY_BATCH];
  size_t count = 0;
  if (!ms_io_wait(poll->timeout_ns, ready, MS_COUNT_OF(ready), &count)) count = 0;
  ms_watch_turn();
  for (size_t i = 0; i < count; i++)
    if (ready[i].fd < sched->fd_queues.len) prk_deliver(sched, (int)ready[i].fd, ready[i].bits);
}

/* The poll (libuv's included, about 16 KiB of frames) runs on the scheduler's own slot, not on the parking task's
 * stack: otherwise every parked task keeps a page the poll dirtied far below its own frames. The poll switches no
 * task and runs no generated code, so the slot needs no published header. */
void ms_park_poll(MsSched *sched, int64_t timeout_ns) {
  PrkPoll poll = {.sched = sched, .timeout_ns = timeout_ns};
  if (sched->current == NULL) {
    prk_poll_here(&poll);
    return;
  }
  if (sched->poll_stack == NULL) {
    uint8_t *slot = NULL;
    if (!ms_stacks_acquire(&sched->stacks, MS_STACK_SLOT, &slot) || !ms_stack_commit_top(slot, MS_STACK_SLOT)) {
      ms_fault_text(MS_FAULT_KIND_OUT_OF_MEMORY, "out of memory: cannot map the scheduler's poll stack");
      return;
    }
    sched->poll_stack = slot;
  }
  ms_ctx_run_on_slot(sched->poll_stack, prk_poll_here, &poll);
}

/* ---- idle path & mail ---- */

static int64_t prk_next_timeout(MsSched *sched, int64_t now) {
  PrkTimerCheck check = {.sched = sched, .fresh = NULL};
  MsTimer top = {0};
  while (ms_timers_peek(&sched->timers, &top)) {
    if (prk_timer_live(&check, top)) return top.deadline > now ? top.deadline - now : 0;
    ms_timers_pop(&sched->timers);
  }
  return -1;
}

static void prk_abandon_wait(MsSched *sched) {
  MsTask *const current = sched->current;
  if (current == NULL || current->state != MS_STATE_WAITING) return;
  ms_token_abandon(sched, current);
  for (size_t i = 0; i < sched->slots.len; i++) {
    MsTask *const task = sched->slots.ptr[i].task;
    if (task != NULL && task->joiner == current->handle) task->joiner = 0;
  }
  current->deadline = MS_NO_DEADLINE;
  current->state = MS_STATE_RUNNING;
}

bool ms_park_drain_mail(MsSched *sched) {
  if (sched->draining_mail) return false;
  sched->draining_mail = true;
  MsMail *mail = ms_isolate_take();
  const size_t before = sched->ready_len;
  bool stopped = false;
  while (mail != NULL) {
    MsMail *const next = mail->next;
    if (mail->kind == MS_MAIL_TOKEN) {
      ms_token_post(mail->a);
      ms_mail_free(mail);
    } else if (mail->kind == MS_MAIL_STOP) {
      ms_sched_stop((uint8_t)mail->a);
      stopped = true;
      ms_mail_free(mail);
    } else if (mail->kind == MS_MAIL_WAKE_FD) {
      ms_task_wake_fd(mail->a, (int)mail->b);
      ms_mail_free(mail);
    } else if (ms_isolate_mail_kind(mail->kind) != NULL) {
      ms_isolate_mail_kind(mail->kind)->handle(mail);
    } else {
      promise_mail(mail);
    }
    mail = next;
  }
  sched->draining_mail = false;
  return stopped || sched->ready_len != before;
}

void ms_sched_drain_mail(void) { (void)ms_park_drain_mail(ms_sched()); }

bool ms_sched_can_park(void) {
  if (ms_isolate_self() == MS_NO_ISOLATE) return false;
  const MsSched *const sched = ms_sched();
  return sched->current != NULL && sched->current->state == MS_STATE_RUNNING && sched->polled && !sched->draining_mail;
}

static void prk_idle_until_ready(MsSched *sched) {
  for (;;) {
    if (ms_sched_stop_request() != 0 && ms_park_cancel_all(sched)) return;
    const bool timed = sched->timers.heap.len != 0;
    const int64_t now = timed ? ms_sched_now() : 0;
    if (timed) ms_park_expire(sched, now);
    if (sched->ready_len != 0) return;
    if (ms_isolate_has_mail()) {
      if (ms_park_drain_mail(sched)) return;
      continue;
    }
    int64_t timeout_ns = timed ? prk_next_timeout(sched, now) : -1;
    int64_t wait_ns = -1;
    if (promise_idle_work(&wait_ns)) return;
    if (wait_ns >= 0 && (timeout_ns < 0 || wait_ns < timeout_ns)) timeout_ns = wait_ns;
    if (timeout_ns < 0 && sched->fd_waiting == 0 && sched->remote_tokens == 0 && !sched->hooks.service) {
      prk_abandon_wait(sched);
      ms_fault_text(MS_FAULT_KIND_DEADLOCK, prk_deadlock_message);
    }
    ms_stacks_trim(&sched->stacks, PRK_IDLE_TRIM_WARM);
    if (sched->hooks.flush_output != NULL) sched->hooks.flush_output();
    if (!ms_isolate_idle_enter()) continue;
    if (promise_work_pending()) {
      ms_isolate_idle_leave();
      continue;
    }
    ms_park_poll(sched, timeout_ns);
    ms_isolate_idle_leave();
  }
}

void ms_park_idle(MsSched *sched) {
  prk_idle_until_ready(sched);
  promise_idle_over();
}

uint32_t ms_task_wait_fd_at(int fd, uint32_t events, int64_t at_ns) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  if (ms_cancel_flag() != 0 || ms_stats_park()) return MS_WAIT_CANCELLED;
  if (fd >= 0) {
    bool ready_now = false;
    if (!ms_park_watch(sched, task, fd, events, &ready_now)) return MS_WAIT_FAILED;
    if (ready_now) return (events & (MS_WAIT_READ | MS_WAIT_WRITE)) | MS_WAIT_UNPOLLED;
  }
  task->wait_events = events;
  ms_park_set_deadline(sched, task, at_ns);
  task->state = MS_STATE_WAITING;
  ms_task_switch_away(sched);
  return task->wait_result;
}

uint32_t ms_task_wait_fd(int fd, uint32_t events, int64_t timeout_ns) {
  return ms_task_wait_fd_at(fd, events, ms_sched_deadline_after(timeout_ns));
}

uint32_t ms_task_sleep(int64_t ns) { return ms_task_wait_fd(-1, 0, ns > 0 ? ns : 0); }

/* The descriptor wait of @std/io streams: the ready bits, 0 when the descriptor cannot be watched, -1 when the
 * task's read limit or an enclosing promise's deadline passed, -2 when the task was cancelled. A descriptor the
 * poller cannot watch reads as ready after a short sleep, so a stream retrying it never spins. */
int64_t msrt_fd_wait(int64_t fd, int64_t events) {
  if (fd < 0) return 0;
  const uint32_t asked = (uint32_t)events & (MS_WAIT_READ | MS_WAIT_WRITE);
  const int64_t at = ms_task_defer_deadline();
  uint32_t got = ms_task_wait_fd_at((int)fd, asked, at);
  if ((got & MS_WAIT_UNPOLLED) != 0) {
    const int64_t retry = ms_sched_deadline_after(PRK_UNPOLLED_RETRY_NS);
    got = ms_task_wait_fd_at(-1, 0, retry < at ? retry : at);
    if ((got & MS_WAIT_CANCELLED) == 0 && ms_sched_now() < at && !ms_task_read_limit_passed()) return asked;
  }
  if ((got & MS_WAIT_CANCELLED) != 0) return -2;
  if ((got & MS_WAIT_TIMEOUT) != 0) return -1;
  return (got & MS_WAIT_FAILED) != 0 ? 0 : (int64_t)(got & (MS_WAIT_READ | MS_WAIT_WRITE | MS_WAIT_HUP));
}

void ms_task_wake_fd(MsTaskHandle handle, int fd) {
  MsSched *const sched = ms_sched_if_any();
  if (sched == NULL || handle == 0) return;
  MsTask *const task = ms_task_lookup(sched, handle);
  if (task != NULL && task->state == MS_STATE_WAITING && task->wait_fd == fd) ms_park_wake(sched, task, MS_WAIT_READ);
}

void ms_task_wake_fd_remote(uint32_t isolate, MsTaskHandle handle, int fd) {
  if (handle == 0 || isolate == MS_NO_ISOLATE) return;
  if (isolate == ms_isolate_self()) {
    ms_task_wake_fd(handle, fd);
    return;
  }
  MsMail *const mail = ms_mail_alloc();
  mail->kind = MS_MAIL_WAKE_FD;
  mail->from = ms_isolate_self();
  mail->a = handle;
  mail->b = (uint64_t)(uint32_t)fd;
  if (!ms_isolate_post(isolate, mail)) ms_mail_free(mail);
}

void ms_park_free(MsSched *sched) {
  ms_timers_free(&sched->timers);
  ms_fd_queue_list_free(&sched->fd_queues);
  ms_waiter_list_free(&sched->waiters);
}

/* ---- wait words & tokens ---- */

static MsToken *prk_token_find(const MsSched *sched, uint64_t id) {
  const size_t index = (size_t)(id & 0xffffffffu);
  if (index == 0 || index > sched->tokens.len) return NULL;
  MsToken *const token = &sched->tokens.ptr[index - 1];
  const bool current = token->live && token->generation == ((id >> 32) & MS_TOKEN_GENERATION_MASK) &&
                       (id >> MS_TOKEN_ISOLATE_SHIFT) == sched->isolate;
  return current ? token : NULL;
}

bool ms_token_is_remote(const MsSched *sched, uint64_t id) {
  if ((id & PRK_WORD_TASK) != 0) {
    const MsTask *const task = ms_task_lookup(sched, id & ~PRK_WORD_TASK);
    return task != NULL && task->wait_token == id && task->wait_remote;
  }
  const MsToken *const token = prk_token_find(sched, id);
  return token != NULL && token->remote;
}

void ms_token_abandon(MsSched *sched, MsTask *task) {
  if (task->wait_token == 0) return;
  if ((task->wait_token & PRK_WORD_TASK) != 0) {
    if (task->wait_remote) {
      task->wait_remote = false;
      sched->remote_tokens--;
    }
    task->wait_token = 0;
    return;
  }
  MsToken *const token = prk_token_find(sched, task->wait_token);
  if (token != NULL) token->waiter = 0;
  task->wait_token = 0;
}

uint64_t ms_token_new(uint32_t flags) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  size_t index = 0;
  MsToken *token = NULL;
  if (sched->free_tokens.len > 0) {
    index = sched->free_tokens.ptr[--sched->free_tokens.len];
    token = &sched->tokens.ptr[index];
  } else {
    index = sched->tokens.len;
    ms_token_list_push(&sched->tokens, (MsToken){0});
    token = &sched->tokens.ptr[index];
  }
  const bool remote = (flags & MS_TOKEN_REMOTE) != 0;
  token->generation++;
  token->live = true;
  token->remote = remote;
  token->waiter = 0;
  token->has_post = false;
  if (remote) sched->remote_tokens++;
  return (uint64_t)sched->isolate << MS_TOKEN_ISOLATE_SHIFT | (uint64_t)token->generation << 32 | (uint64_t)(index + 1);
}

static bool prk_take_post(MsToken *token) {
  if (!token->has_post) return false;
  token->has_post = false;
  return true;
}

static bool prk_watch_begin(const MsTask *task, uint64_t word, bool *watched) {
  *watched = task->watch != NULL && !ms_task_shielded(task);
  if (*watched && ms_group_park_begin(word)) {
    (void)ms_group_park_end();
    return true;
  }
  return false;
}

uint32_t ms_token_park_at(uint64_t id, int64_t at_ns) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  MsToken *token = prk_token_find(sched, id);
  if (token == NULL) return MS_WAIT_FAILED;
  if (prk_take_post(token)) return 0;
  if (ms_cancel_flag() != 0 || ms_stats_park()) return MS_WAIT_CANCELLED;
  if (token->waiter != 0) return MS_WAIT_FAILED;
  bool watched = false;
  if (prk_watch_begin(task, id, &watched)) return MS_WAIT_CANCELLED;
  token->waiter = task->handle;
  task->wait_token = id;
  task->wait_events = 0;
  ms_park_set_deadline(sched, task, at_ns);
  task->state = MS_STATE_WAITING;
  ms_task_switch_away(sched);
  const uint32_t result = task->wait_result;
  token = prk_token_find(sched, id);
  if (result == 0 && (token == NULL || !prk_take_post(token))) {
    if (watched) (void)ms_group_park_end();
    return MS_WAIT_FAILED;
  }
  return watched && ms_group_park_end() ? MS_WAIT_CANCELLED : result;
}

uint32_t ms_token_park(uint64_t id, int64_t timeout_ns) {
  return ms_token_park_at(id, ms_sched_deadline_after(timeout_ns));
}

uint64_t ms_task_wait_word(void) { return PRK_WORD_TASK | ms_task_running()->handle; }

uint32_t ms_task_park_word(int64_t at_ns, bool remote) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  if (ms_cancel_flag() != 0 || ms_stats_park()) return MS_WAIT_CANCELLED;
  const uint64_t word = PRK_WORD_TASK | task->handle;
  bool watched = false;
  if (prk_watch_begin(task, word, &watched)) return MS_WAIT_CANCELLED;
  task->wait_token = word;
  task->wait_remote = remote;
  sched->remote_tokens += remote ? 1 : 0;
  task->wait_events = 0;
  ms_park_set_deadline(sched, task, at_ns);
  task->state = MS_STATE_WAITING;
  ms_task_switch_away(sched);
  const uint32_t result = task->wait_result;
  return watched && ms_group_park_end() ? MS_WAIT_CANCELLED : result;
}

void ms_token_post(uint64_t id) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  if ((id & PRK_WORD_TASK) != 0) {
    MsTask *const parked = ms_task_lookup(sched, id & ~PRK_WORD_TASK);
    if (parked != NULL && parked->state == MS_STATE_WAITING && parked->wait_token == id) ms_park_wake(sched, parked, 0);
    return;
  }
  MsToken *const token = prk_token_find(sched, id);
  if (token == NULL || token->has_post) return;
  token->has_post = true;
  if (token->waiter != 0) {
    MsTask *const waiter = ms_task_lookup(sched, token->waiter);
    if (waiter != NULL) ms_park_wake(sched, waiter, 0);
  }
}

void ms_token_free(uint64_t id) {
  MsSched *const sched = ms_sched_if_any();
  if (sched == NULL) return;
  (void)ms_task_running();
  MsToken *const token = prk_token_find(sched, id);
  if (token == NULL || token->waiter != 0) return;
  token->live = false;
  token->has_post = false;
  if (token->remote) sched->remote_tokens--;
  token->remote = false;
  if (token->generation < MS_TOKEN_GENERATION_MASK)
    ms_index_list_push(&sched->free_tokens, (uint32_t)((id & 0xffffffffu) - 1));
}

void ms_token_park_shielded(uint64_t id) {
  ms_shield_enter();
  for (uint32_t result = 1; result != 0 && result != MS_WAIT_FAILED;) result = ms_token_park(id, -1);
  ms_shield_exit();
}

uint64_t ms_wake_slot_arm(_Atomic(uint64_t) *slot) {
  const uint64_t token = ms_token_new(MS_TOKEN_REMOTE);
  atomic_store(slot, token);
  return token;
}
void ms_wake_slot_wake(_Atomic(uint64_t) *slot) {
  const uint64_t token = atomic_exchange(slot, 0);
  if (token != 0) ms_token_post_remote(token);
}
void ms_wake_slot_disarm(_Atomic(uint64_t) *slot, uint64_t token) {
  atomic_store(slot, 0);
  ms_token_free(token);
}

void ms_token_free_all(MsSched *sched) {
  ms_token_list_free(&sched->tokens);
  ms_index_list_free(&sched->free_tokens);
}

MsSysMutex *msrt_mutex_new(void) { return ms_sys_mutex_new(); }
void msrt_mutex_lock(MsSysMutex *m) { ms_sys_mutex_lock(m); }
void msrt_mutex_unlock(MsSysMutex *m) { ms_sys_mutex_unlock(m); }
void msrt_mutex_free(MsSysMutex *m) { ms_sys_mutex_free(m); }

void msrt_cancel_deliver(void) { ms_cancel_deliver(); }

void msrt_cancel_point(void) {
  static _Thread_local uint32_t ops;
  if ((++ops & 0xffu) != 0) return;
  ms_task_yield();
  if (ms_cancel_flag() != 0) ms_cancel_deliver();
}

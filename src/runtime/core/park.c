/* park.c: waiting on descriptors/timers/tokens, timer binary heaps, and idle loop. */
#include "runtime/core/scheduler.h"

#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/isolate.h"

enum {
  PRK_READY_BATCH = 64,
  PRK_MIN_TIMER_LIMIT = 1024,
  PRK_IDLE_TRIM_WARM = 256,
};

#define PRK_WAITER_PRIVATE ((uint32_t)MS_WAIT_PROMISE)
#define PRK_WORD_TASK (UINT64_C(1) << 63)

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
    if (!prk_earlier(moving, items[parent])) {
      break;
    }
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
    if (child >= heap->len) {
      break;
    }
    if (child + 1 < heap->len && prk_earlier(items[child + 1], items[child])) {
      child++;
    }
    if (!prk_earlier(items[child], moving)) {
      break;
    }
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
  if (!ms_timer_list_pop(heap, &last) || heap->len == 0) {
    return;
  }
  heap->ptr[0] = last;
  prk_sift_down(heap, 0);
}

void ms_timers_retain(MsTimers *timers, bool (*keep)(void *context, MsTimer timer), void *context) {
  MsTimerList *const heap = &timers->heap;
  size_t kept = 0;
  for (size_t i = 0; i < heap->len; i++) {
    if (keep(context, heap->ptr[i])) {
      heap->ptr[kept++] = heap->ptr[i];
    }
  }
  ms_timer_list_truncate(heap, kept);
  for (size_t i = kept / 2; i > 0; i--) {
    prk_sift_down(heap, i - 1);
  }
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
  while (index >= sched->fd_queues.len) {
    ms_fd_queue_list_push(&sched->fd_queues, (MsFdQueue){0});
  }
  return &sched->fd_queues.ptr[index];
}

static void prk_append_node(MsSched *sched, MsFdQueue *queue, MsNode node) {
  MsWaiter *const waiter = &sched->waiters.ptr[node - 1];
  waiter->next = 0;
  waiter->prev = queue->newest;
  if (queue->newest != 0) {
    sched->waiters.ptr[queue->newest - 1].next = node;
  } else {
    queue->oldest = node;
  }
  queue->newest = node;
}

static void prk_unlink_node(MsSched *sched, MsFdQueue *queue, MsNode node) {
  const MsWaiter waiter = sched->waiters.ptr[node - 1];
  if (waiter.prev != 0) {
    sched->waiters.ptr[waiter.prev - 1].next = waiter.next;
  } else {
    queue->oldest = waiter.next;
  }
  if (waiter.next != 0) {
    sched->waiters.ptr[waiter.next - 1].prev = waiter.prev;
  } else {
    queue->newest = waiter.prev;
  }
}

static uint32_t prk_combined_events(const MsSched *sched, const MsFdQueue *queue, uint32_t asked) {
  for (MsNode node = queue->oldest; node != 0; node = sched->waiters.ptr[node - 1].next) {
    const uint32_t other = sched->waiters.ptr[node - 1].events & ~PRK_WAITER_PRIVATE;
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
  (void)sched->poll.watch(fd, (asked != 0 ? asked : MS_WAIT_READ) | edge);
}

bool ms_park_watch(MsSched *sched, MsTask *task, int fd, uint32_t events, bool *ready_now) {
  MsFdQueue *const queue = prk_queue_of(sched, fd);
  *ready_now = false;
  const int armed = sched->poll.watch(fd, prk_combined_events(sched, queue, events));
  if (armed == MS_POLL_ALWAYS) {
    *ready_now = true;
    return true;
  }
  if (armed != MS_POLL_ARMED) {
    return false;
  }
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
  if (queue->oldest == 0) {
    sched->poll.unwatch(fd);
  } else {
    ms_park_rearm(sched, fd);
  }
}

int ms_sched_fd_wait_begin(uint64_t id, int fd, uint32_t events) {
  MsSched *const sched = ms_sched();
  MsFdQueue *const queue = prk_queue_of(sched, fd);
  const int armed = sched->poll.watch(fd, prk_combined_events(sched, queue, events));
  if (armed != MS_POLL_ARMED) {
    return armed;
  }
  const MsNode node = prk_node_alloc(sched);
  sched->waiters.ptr[node - 1] = (MsWaiter){.owner = id, .events = events | MS_WAIT_PROMISE, .fd = fd};
  prk_append_node(sched, queue, node);
  sched->fd_waiting++;
  return MS_POLL_ARMED;
}

void ms_sched_fd_wait_end(uint64_t id, int fd) {
  MsSched *const sched = ms_sched();
  if (fd < 0 || (size_t)fd >= sched->fd_queues.len) {
    return;
  }
  for (MsNode node = sched->fd_queues.ptr[fd].oldest; node != 0; node = sched->waiters.ptr[node - 1].next) {
    const MsWaiter *const waiter = &sched->waiters.ptr[node - 1];
    if (waiter->owner == id && (waiter->events & MS_WAIT_PROMISE) != 0) {
      prk_leave_node(sched, fd, node);
      return;
    }
  }
}

void ms_park_wake(MsSched *sched, MsTask *task, uint32_t result) {
  if (task->state != MS_STATE_WAITING) {
    return;
  }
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

typedef struct PrkDeadlineCheck {
  const MsSched *sched;
  uint64_t own;
  int64_t fresh;
} PrkDeadlineCheck;

static bool prk_timer_live(void *context, MsTimer timer) {
  const PrkDeadlineCheck *const check = context;
  if (timer.handle == check->own && timer.deadline == check->fresh) {
    return true;
  }
  const MsTask *const task = ms_task_lookup(check->sched, timer.handle);
  return task != NULL && task->state == MS_STATE_WAITING && task->deadline == timer.deadline;
}

static bool prk_kill_live(void *context, MsTimer timer) {
  const MsSched *const sched = context;
  const MsTask *const task = ms_task_lookup(sched, timer.handle);
  return task != NULL && task->state != MS_STATE_DONE && task->kill_at == timer.deadline;
}

static bool prk_external_live(void *context, MsTimer timer) {
  const MsSched *const sched = context;
  return sched->hooks.timer_live(timer.handle, timer.deadline);
}

static void prk_arm_timer(MsTimers *timers, size_t *limit, uint64_t id, int64_t at_ns,
                          bool (*keep)(void *context, MsTimer timer), void *context) {
  ms_timers_push(timers, (MsTimer){.deadline = at_ns, .handle = id});
  if (timers->heap.len > *limit) {
    ms_timers_retain(timers, keep, context);
    const size_t doubled = timers->heap.len * 2;
    *limit = doubled > PRK_MIN_TIMER_LIMIT ? doubled : PRK_MIN_TIMER_LIMIT;
  }
}

void ms_park_set_deadline(MsSched *sched, MsTask *task, int64_t at_ns) {
  task->deadline = MS_NO_DEADLINE;
  int64_t at = at_ns < 0 ? MS_NO_DEADLINE : at_ns;
  if (task->read_limit < at) {
    at = task->read_limit;
  }
  if (at == MS_NO_DEADLINE) {
    return;
  }
  task->deadline = at;
  PrkDeadlineCheck check = {.sched = sched, .own = task->handle, .fresh = at};
  prk_arm_timer(&sched->timers, &sched->timer_limit, task->handle, at, prk_timer_live, &check);
}

void ms_park_arm_kill(MsSched *sched, MsTask *task, int64_t at_ns) {
  task->kill_at = at_ns;
  prk_arm_timer(&sched->kills, &sched->kill_limit, task->handle, at_ns, prk_kill_live, sched);
}

void ms_sched_arm(uint64_t id, int64_t at_ns) {
  MsSched *const sched = ms_sched();
  prk_arm_timer(&sched->external, &sched->external_limit, id, at_ns, prk_external_live, sched);
}

void ms_park_expire(MsSched *sched, int64_t now) {
  MsTimer due = {0};
  while (ms_timers_peek(&sched->external, &due) && due.deadline <= now) {
    ms_timers_pop(&sched->external);
    if (sched->hooks.timer_live(due.handle, due.deadline)) {
      sched->hooks.timer_fire(due.handle, due.deadline);
    }
  }
  while (ms_timers_peek(&sched->kills, &due) && due.deadline <= now) {
    ms_timers_pop(&sched->kills);
    MsTask *const task = ms_task_lookup(sched, due.handle);
    if (task != NULL && task->state != MS_STATE_DONE && task->kill_at == due.deadline) {
      ms_task_cancel(due.handle);
    }
  }
  while (ms_timers_peek(&sched->timers, &due) && due.deadline <= now) {
    ms_timers_pop(&sched->timers);
    MsTask *const task = ms_task_lookup(sched, due.handle);
    if (task != NULL && task->state == MS_STATE_WAITING && task->deadline == due.deadline) {
      ms_park_wake(sched, task, MS_WAIT_TIMEOUT);
    }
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
    const MsNode this_node = node;
    node = waiter.next;
    if ((waiter.events & MS_WAIT_PROMISE) != 0) {
      const uint32_t wanted = bits & (waiter.events | MS_WAIT_HUP) & (MS_WAIT_READ | MS_WAIT_WRITE | MS_WAIT_HUP);
      const MsFdNotify notify = sched->hooks.fd_ready;
      if (wanted != 0 && notify != NULL && notify(waiter.owner, wanted)) {
        prk_leave_node(sched, fd, this_node);
      }
      continue;
    }
    MsTask *const task = ms_task_lookup(sched, waiter.owner);
    if (task != NULL) {
      const uint32_t woken = bits & (task->wait_events | MS_WAIT_HUP);
      if (woken != 0) {
        ms_park_wake(sched, task, woken);
      }
    }
  }
  if (sched->fd_queues.ptr[fd].oldest != 0) {
    ms_park_rearm(sched, fd);
  }
}

typedef struct PrkPoll {
  MsSched *sched;
  int64_t timeout_ns;
} PrkPoll;

static void prk_poll_here(void *argument) {
  const PrkPoll *const poll = argument;
  MsSched *const sched = poll->sched;
  MsPollReady ready[PRK_READY_BATCH];
  const long count = sched->poll.wait(poll->timeout_ns, ready, MS_COUNT_OF(ready));
  ms_watch_turn();
  for (long i = 0; i < count; i++) {
    if (ready[i].fd < sched->fd_queues.len) {
      prk_deliver(sched, (int)ready[i].fd, ready[i].bits);
    }
  }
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
      sched->hooks.fault(MS_FAULT_KIND_OUT_OF_MEMORY, "out of memory: cannot map the scheduler's poll stack");
      return;
    }
    sched->poll_stack = slot;
  }
  ms_ctx_run_on_slot(sched->poll_stack, prk_poll_here, &poll);
}

/* ---- idle path & mail ---- */

static void prk_next_heap_timeout(MsTimers *timers, int64_t now, bool (*keep)(void *context, MsTimer timer),
                                  void *context, int64_t *best) {
  MsTimer top = {0};
  while (ms_timers_peek(timers, &top)) {
    if (!keep(context, top)) {
      ms_timers_pop(timers);
      continue;
    }
    const int64_t until = top.deadline > now ? top.deadline - now : 0;
    if (*best < 0 || until < *best) {
      *best = until;
    }
    return;
  }
}

static int64_t prk_next_timeout(MsSched *sched, int64_t now) {
  int64_t timeout_ns = -1;
  PrkDeadlineCheck check = {.sched = sched, .own = 0, .fresh = 0};
  prk_next_heap_timeout(&sched->timers, now, prk_timer_live, &check, &timeout_ns);
  prk_next_heap_timeout(&sched->kills, now, prk_kill_live, sched, &timeout_ns);
  prk_next_heap_timeout(&sched->external, now, prk_external_live, sched, &timeout_ns);
  return timeout_ns;
}

static void prk_abandon_wait(MsSched *sched) {
  MsTask *const current = sched->current;
  if (current == NULL || current->state != MS_STATE_WAITING) {
    return;
  }
  ms_token_abandon(sched, current);
  for (size_t i = 0; i < sched->slots.len; i++) {
    MsTask *const task = sched->slots.ptr[i].task;
    if (task != NULL && task->joiner == current->handle) {
      task->joiner = 0;
    }
  }
  current->deadline = MS_NO_DEADLINE;
  current->state = MS_STATE_RUNNING;
}

bool ms_park_drain_mail(MsSched *sched) {
  if (sched->draining_mail) {
    return false;
  }
  sched->draining_mail = true;
  MsMail *mail = ms_isolate_take();
  const size_t before = sched->ready_len;
  bool stopped = false;
  while (mail != NULL) {
    MsMail *const next = mail->next;
    if (mail->kind == MS_MAIL_TOKEN) {
      ms_token_post(mail->a, mail->b);
      ms_free(mail);
    } else if (mail->kind == MS_MAIL_STOP) {
      ms_sched_stop((uint8_t)mail->a);
      stopped = true;
      ms_free(mail);
    } else if (mail->kind == MS_MAIL_WAKE_FD) {
      ms_task_wake_fd(mail->a, (int)mail->b);
      ms_free(mail);
    } else if (ms_isolate_mail_kind(mail->kind) != NULL) {
      ms_isolate_mail_kind(mail->kind)->handle(mail);
    } else if (sched->hooks.mail != NULL) {
      sched->hooks.mail(mail);
    } else {
      ms_free(mail);
    }
    mail = next;
  }
  sched->draining_mail = false;
  return stopped || sched->ready_len != before;
}

void ms_sched_drain_mail(void) { (void)ms_park_drain_mail(ms_sched()); }

bool ms_sched_can_park(void) {
  if (ms_isolate_self() == MS_NO_ISOLATE) {
    return false;
  }
  const MsSched *const sched = ms_sched();
  return sched->current != NULL && sched->current->state == MS_STATE_RUNNING && sched->poll.wait != NULL &&
         !sched->draining_mail;
}

static void prk_idle_until_ready(MsSched *sched) {
  for (;;) {
    if (ms_sched_stop_request() != 0 && ms_park_cancel_all(sched)) {
      return;
    }
    const bool timed = sched->timers.heap.len != 0 || sched->kills.heap.len != 0 || sched->external.heap.len != 0;
    const int64_t now = timed ? ms_sched_now() : 0;
    if (timed) {
      ms_park_expire(sched, now);
    }
    if (sched->ready_len != 0) {
      return;
    }
    if (ms_isolate_has_mail() && ms_park_drain_mail(sched)) {
      return;
    }
    int64_t timeout_ns = timed ? prk_next_timeout(sched, now) : -1;
    if (sched->hooks.idle != NULL) {
      int64_t wait_ns = -1;
      if (sched->hooks.idle(&wait_ns)) {
        return;
      }
      if (wait_ns >= 0 && (timeout_ns < 0 || wait_ns < timeout_ns)) {
        timeout_ns = wait_ns;
      }
    }
    if (timeout_ns < 0 && sched->fd_waiting == 0 && sched->remote_tokens == 0 && !sched->hooks.service) {
      prk_abandon_wait(sched);
      sched->hooks.fault(MS_FAULT_KIND_DEADLOCK, prk_deadlock_message);
    }
    ms_stacks_trim(&sched->stacks, PRK_IDLE_TRIM_WARM);
    if (sched->hooks.flush_output != NULL) {
      sched->hooks.flush_output();
    }
    if (!ms_isolate_idle_enter()) {
      continue;
    }
    if (sched->hooks.pending != NULL && sched->hooks.pending()) {
      ms_isolate_idle_leave();
      continue;
    }
    ms_park_poll(sched, timeout_ns);
    ms_isolate_idle_leave();
  }
}

void ms_park_idle(MsSched *sched) {
  prk_idle_until_ready(sched);
  if (sched->hooks.idle_over != NULL) {
    sched->hooks.idle_over();
  }
}

uint32_t ms_task_wait_fd_at(int fd, uint32_t events, int64_t at_ns) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  if (ms_cancel_flag() != 0 || ms_stats_park()) {
    return MS_WAIT_CANCELLED;
  }
  if (fd >= 0) {
    bool ready_now = false;
    if (!ms_park_watch(sched, task, fd, events, &ready_now)) {
      return MS_WAIT_FAILED;
    }
    if (ready_now) {
      return events & (MS_WAIT_READ | MS_WAIT_WRITE);
    }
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

void ms_task_wake_fd(MsTaskHandle handle, int fd) {
  MsSched *const sched = ms_sched_if_any();
  if (sched == NULL || handle == 0) {
    return;
  }
  MsTask *const task = ms_task_lookup(sched, handle);
  if (task != NULL && task->state == MS_STATE_WAITING && task->wait_fd == fd) {
    ms_park_wake(sched, task, MS_WAIT_READ);
  }
}

void ms_task_wake_fd_remote(uint32_t isolate, MsTaskHandle handle, int fd) {
  if (handle == 0 || isolate == MS_NO_ISOLATE) {
    return;
  }
  if (isolate == ms_isolate_self()) {
    ms_task_wake_fd(handle, fd);
    return;
  }
  MsMail *const mail = ms_alloc_zeroed(sizeof *mail);
  mail->kind = MS_MAIL_WAKE_FD;
  mail->from = ms_isolate_self();
  mail->a = handle;
  mail->b = (uint64_t)(uint32_t)fd;
  if (!ms_isolate_post(isolate, mail)) {
    ms_free(mail);
  }
}

void ms_park_free(MsSched *sched) {
  ms_timers_free(&sched->timers);
  ms_timers_free(&sched->kills);
  ms_timers_free(&sched->external);
  ms_fd_queue_list_free(&sched->fd_queues);
  ms_waiter_list_free(&sched->waiters);
}

/* ---- wait words & tokens ---- */

static MsToken *prk_token_find(const MsSched *sched, uint64_t id) {
  const size_t index = (size_t)(id & 0xffffffffu);
  if (index == 0 || index > sched->tokens.len) {
    return NULL;
  }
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
  if (task->wait_token == 0) {
    return;
  }
  if ((task->wait_token & PRK_WORD_TASK) != 0) {
    if (task->wait_remote) {
      task->wait_remote = false;
      sched->remote_tokens--;
    }
    task->wait_token = 0;
    return;
  }
  MsToken *const token = prk_token_find(sched, task->wait_token);
  if (token != NULL) {
    token->waiter = 0;
  }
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
  if (remote) {
    sched->remote_tokens++;
  }
  return (uint64_t)sched->isolate << MS_TOKEN_ISOLATE_SHIFT | (uint64_t)token->generation << 32 |
         (uint64_t)(index + 1);
}

static bool prk_take_post(MsToken *token, uint64_t *value) {
  if (!token->has_post) {
    return false;
  }
  if (value != NULL) {
    *value = token->value;
  }
  token->has_post = false;
  return true;
}

static bool prk_watch_begin(const MsSched *sched, const MsTask *task, uint64_t word, bool *watched) {
  *watched = task->watch != NULL && !ms_task_shielded(task) && sched->hooks.park_begin != NULL;
  if (*watched && sched->hooks.park_begin(word)) {
    (void)sched->hooks.park_end();
    return true;
  }
  return false;
}

MsTokenStatus ms_token_park_at(uint64_t id, int64_t at_ns, uint64_t *value, uint32_t *result) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  MsToken *token = prk_token_find(sched, id);
  if (token == NULL) {
    return MS_TOKEN_NO_SUCH_TOKEN;
  }
  *result = 0;
  if (prk_take_post(token, value)) {
    return MS_TOKEN_OK;
  }
  if (ms_cancel_flag() != 0 || ms_stats_park()) {
    *result = MS_WAIT_CANCELLED;
    return MS_TOKEN_OK;
  }
  if (token->waiter != 0) {
    return MS_TOKEN_BUSY;
  }
  bool watched = false;
  if (prk_watch_begin(sched, task, id, &watched)) {
    *result = MS_WAIT_CANCELLED;
    return MS_TOKEN_OK;
  }
  token->waiter = task->handle;
  task->wait_token = id;
  task->wait_events = 0;
  ms_park_set_deadline(sched, task, at_ns);
  task->state = MS_STATE_WAITING;
  ms_task_switch_away(sched);
  *result = task->wait_result;
  token = prk_token_find(sched, id);
  if (*result == 0 && (token == NULL || !prk_take_post(token, value))) {
    return MS_TOKEN_NO_SUCH_TOKEN;
  }
  if (watched && sched->hooks.park_end()) {
    *result = MS_WAIT_CANCELLED;
  }
  return MS_TOKEN_OK;
}

MsTokenStatus ms_token_park(uint64_t id, int64_t timeout_ns, uint64_t *value, uint32_t *result) {
  return ms_token_park_at(id, ms_sched_deadline_after(timeout_ns), value, result);
}

uint64_t ms_task_wait_word(void) { return PRK_WORD_TASK | ms_task_running()->handle; }

uint32_t ms_task_park_word(int64_t at_ns, bool remote) {
  MsSched *const sched = ms_sched();
  MsTask *const task = ms_task_running();
  if (ms_cancel_flag() != 0 || ms_stats_park()) {
    return MS_WAIT_CANCELLED;
  }
  const uint64_t word = PRK_WORD_TASK | task->handle;
  bool watched = false;
  if (prk_watch_begin(sched, task, word, &watched)) {
    return MS_WAIT_CANCELLED;
  }
  task->wait_token = word;
  task->wait_remote = remote;
  sched->remote_tokens += remote ? 1 : 0;
  task->wait_events = 0;
  ms_park_set_deadline(sched, task, at_ns);
  task->state = MS_STATE_WAITING;
  ms_task_switch_away(sched);
  const uint32_t result = task->wait_result;
  return watched && sched->hooks.park_end() ? MS_WAIT_CANCELLED : result;
}

void ms_token_post(uint64_t id, uint64_t value) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  if ((id & PRK_WORD_TASK) != 0) {
    MsTask *const parked = ms_task_lookup(sched, id & ~PRK_WORD_TASK);
    if (parked != NULL && parked->state == MS_STATE_WAITING && parked->wait_token == id) {
      ms_park_wake(sched, parked, 0);
    }
    return;
  }
  MsToken *const token = prk_token_find(sched, id);
  if (token == NULL || token->has_post) {
    return;
  }
  token->has_post = true;
  token->value = value;
  if (token->waiter != 0) {
    MsTask *const waiter = ms_task_lookup(sched, token->waiter);
    if (waiter != NULL) {
      ms_park_wake(sched, waiter, 0);
    }
  }
}

MsTokenStatus ms_token_free(uint64_t id) {
  MsSched *const sched = ms_sched_if_any();
  if (sched == NULL) {
    return MS_TOKEN_OK;
  }
  (void)ms_task_running();
  MsToken *const token = prk_token_find(sched, id);
  if (token == NULL) {
    return MS_TOKEN_OK;
  }
  if (token->waiter != 0) {
    return MS_TOKEN_WAITED_ON;
  }
  token->live = false;
  token->has_post = false;
  if (token->remote) {
    sched->remote_tokens--;
  }
  token->remote = false;
  if (token->generation < MS_TOKEN_GENERATION_MASK) {
    ms_index_list_push(&sched->free_tokens, (uint32_t)((id & 0xffffffffu) - 1));
  }
  return MS_TOKEN_OK;
}

void ms_token_free_all(MsSched *sched) {
  ms_token_list_free(&sched->tokens);
  ms_index_list_free(&sched->free_tokens);
}

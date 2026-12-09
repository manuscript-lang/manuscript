/* task.c: scheduler lifecycle, handle table, ready ring, cooperative switching, and task ABI. */
#include "runtime/core/scheduler.h"

#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/isolate.h"
#include "runtime/sys/sys.h"

enum {
  TSK_MIN_READY = 16,
  TSK_POLL_EVERY = 32,
  TSK_UNWIND_ROUNDS = 1000,
  TSK_STOPPED_LOOK = 4,
  TSK_OUTCOME_CANCELLED = 2,
  TSK_MIN_TIMER_LIMIT = 1024,
  TSK_OVERFLOW_REACH = 1 << 20,
  TSK_GUARD_PAGE = 4096,
  TSK_SPARE_TASKS = 64,
};

_Thread_local MsSched *ms_thread_sched;
static _Atomic(MsSched *) tsk_stop_target;

static const char tsk_depth_message[] =
    "stack overflow: call depth limit exceeded (recursion too deep or stack frames too large); check the "
    "recursion for a missing base case, or iterate instead";

/* ---- scheduler lifecycle & stops ---- */

MsSched *ms_sched_create(void) {
  if (ms_thread_sched == NULL) {
    MsSched *const created = ms_alloc_zeroed(sizeof *created);
    created->timer_limit = TSK_MIN_TIMER_LIMIT;
    created->kill_limit = TSK_MIN_TIMER_LIMIT;
    created->external_limit = TSK_MIN_TIMER_LIMIT;
    ms_thread_sched = created;
  }
  return ms_thread_sched;
}

void ms_sched_set_hooks(const MsSchedHooks *hooks, const MsPollOps *poll) {
  MsSched *const sched = ms_sched();
  sched->hooks = *hooks;
  sched->poll = *poll;
}

uint32_t ms_sched_attach(MsWakeFn wake, void *argument) {
  MsSched *const sched = ms_sched();
  const uint32_t index = ms_isolate_register(wake, argument);
  if (index != MS_NO_ISOLATE) {
    sched->isolate = index;
  }
  return index;
}

void ms_sched_note_queued(void) { ms_sched()->starts_queued = true; }
int64_t ms_sched_now(void) { return ms_sys_monotonic_ns(); }

uint8_t ms_sched_stop_request(void) {
  return ms_thread_sched == NULL ? 0 : atomic_load(&ms_thread_sched->stop_request);
}

static void tsk_raise_cancel(MsTaskHdr *hdr, uint8_t signal) {
  if (atomic_load(&hdr->shield) != 0) {
    return;
  }
  uint8_t seen = atomic_load(&hdr->cancel);
  while (seen < signal && !atomic_compare_exchange_weak(&hdr->cancel, &seen, signal)) {
  }
}

void ms_sched_publish(MsSched *sched, MsTask *task) {
  atomic_store(&sched->published_hdr, &task->unwind.hdr);
  const uint8_t stop = atomic_load(&sched->stop_request);
  if (stop != 0) {
    tsk_raise_cancel(&task->unwind.hdr, stop);
  }
}

void ms_sched_set_stop_target(void) { atomic_store(&tsk_stop_target, ms_sched()); }

void ms_sched_clear_stop_target(void) {
  MsSched *const sched = ms_sched_if_any();
  if (sched != NULL) {
    atomic_store(&sched->published_hdr, NULL);
  }
  atomic_store(&tsk_stop_target, NULL);
}

void ms_sched_stop_remote(uint8_t signal) {
  MsSched *const sched = atomic_load(&tsk_stop_target);
  if (sched == NULL) {
    return;
  }
  atomic_store(&sched->stop_request, signal);
  MsTaskHdr *const running = atomic_load(&sched->published_hdr);
  if (running != NULL) {
    tsk_raise_cancel(running, signal);
  }
  MsMail *const mail = ms_alloc_zeroed(sizeof *mail);
  mail->kind = MS_MAIL_STOP;
  mail->from = MS_NO_ISOLATE;
  mail->a = signal;
  if (!ms_isolate_post(sched->isolate, mail)) {
    ms_free(mail);
  }
}

void ms_sched_stop(uint8_t signal) { atomic_store_explicit(&ms_sched()->stop_request, signal, memory_order_relaxed); }

void ms_task_destroy(MsSched *sched, MsTask *task) {
  if (task->stack != NULL) {
    ms_stacks_release(&sched->stacks, task->stack, task->stack_length);
  }
  if (task->extra != NULL) {
    for (size_t i = 0; i < task->extra->segments.len; i++) {
      ms_stacks_release(&sched->stacks, task->extra->segments.ptr[i], MS_STACK_SLOT);
    }
    ms_segment_list_free(&task->extra->segments);
    ms_teb_list_free(&task->extra->segment_teb);
    ms_free(task->extra);
  }
  ms_fault_text_free(&task->message);
  ms_free(task);
}

void ms_task_recycle(MsSched *sched, MsTask *task) {
  if (sched->spare_count >= TSK_SPARE_TASKS || task->extra != NULL || (task->flags & MS_TASK_FLAG_THREAD) != 0) {
    ms_task_destroy(sched, task);
    return;
  }
  if (task->stack != NULL) {
    ms_stacks_release(&sched->stacks, task->stack, task->stack_length);
  }
  ms_fault_text_free(&task->message);
  *task = (MsTask){0};
  task->argument = sched->spare_tasks;
  sched->spare_tasks = task;
  sched->spare_count++;
}

void ms_task_spares_free(MsSched *sched) {
  while (sched->spare_tasks != NULL) {
    MsTask *const task = sched->spare_tasks;
    sched->spare_tasks = task->argument;
    task->argument = NULL;
    ms_task_destroy(sched, task);
  }
  sched->spare_count = 0;
}

void ms_sched_teardown(void) {
  MsSched *const sched = ms_thread_sched;
  if (sched == NULL) {
    return;
  }
  if (ms_isolate_self() != MS_NO_ISOLATE) {
    ms_isolate_unregister(ms_isolate_self(), sched->hooks.discard_mail);
  }
  if (sched->hooks.teardown != NULL) {
    sched->hooks.teardown();
  }
  for (size_t i = 0; i < sched->slots.len; i++) {
    if (sched->slots.ptr[i].task != NULL) {
      ms_task_destroy(sched, sched->slots.ptr[i].task);
    }
  }
  if (sched->zombie_stack != NULL) {
    ms_stacks_release(&sched->stacks, sched->zombie_stack, sched->zombie_stack_length);
  }
  ms_task_spares_free(sched);
  ms_park_free(sched);
  ms_token_free_all(sched);
  ms_stacks_destroy(&sched->stacks);
  ms_slot_list_free(&sched->slots);
  ms_index_list_free(&sched->free_slots);
  ms_free(sched->ready);
  ms_drop_queue_release();
  ms_thread_sched = NULL;
  ms_free(sched);
}

/* ---- records and handles ---- */

MsTask *ms_task_lookup(const MsSched *sched, MsTaskHandle handle) {
  const size_t index = (size_t)(handle & 0xffffffffu);
  if (index == 0 || index > sched->slots.len) {
    return NULL;
  }
  const MsTaskSlot slot = sched->slots.ptr[index - 1];
  return slot.generation == (uint32_t)(handle >> 32) ? slot.task : NULL;
}

static void tsk_take_slot(MsSched *sched, size_t *index, uint32_t *generation) {
  if (sched->free_slots.len > 0) {
    *index = sched->free_slots.ptr[--sched->free_slots.len];
    MsTaskSlot *const slot = &sched->slots.ptr[*index];
    slot->generation = (slot->generation + 1) & 0x7fffffffu;
    if (slot->generation == 0) {
      slot->generation = 1;
    }
    *generation = slot->generation;
    return;
  }
  *index = sched->slots.len;
  ms_slot_list_push(&sched->slots, (MsTaskSlot){.task = NULL, .generation = 1});
  *generation = 1;
}

static MsTask *tsk_new(MsSched *sched) {
  size_t index = 0;
  uint32_t generation = 0;
  tsk_take_slot(sched, &index, &generation);
  MsTask *task = sched->spare_tasks;
  if (task != NULL) {
    sched->spare_tasks = task->argument;
    task->argument = NULL;
    sched->spare_count--;
  } else {
    task = ms_alloc_zeroed(sizeof *task);
  }
  task->handle = (uint64_t)generation << 32 | (uint64_t)(index + 1);
  task->state = MS_STATE_READY;
  task->wait_fd = -1;
  task->deadline = MS_NO_DEADLINE;
  task->read_limit = MS_NO_DEADLINE;
  task->kill_at = MS_NO_DEADLINE;
  sched->slots.ptr[index].task = task;
  sched->live++;
  ms_isolate_set_load((uint32_t)(sched->live - sched->waiting_roots));
  return task;
}

static void tsk_free(MsSched *sched, MsTask *task) {
  const size_t index = (size_t)(task->handle & 0xffffffffu) - 1;
  sched->slots.ptr[index].task = NULL;
  ms_index_list_push(&sched->free_slots, (uint32_t)index);
  ms_task_recycle(sched, task);
  sched->live--;
  ms_isolate_set_load((uint32_t)(sched->live - sched->waiting_roots));
}

MsTask *ms_task_running_slow(MsSched *sched) {
  if (sched->current == NULL) {
    MsTask *const task = tsk_new(sched);
    task->state = MS_STATE_RUNNING;
    task->flags |= MS_TASK_FLAG_THREAD;
    sched->current = task;
    sched->main_task = task;
    ms_sched_publish(sched, task);
  }
  return sched->current;
}

bool ms_task_stack_overflow_at(uintptr_t address) {
  const MsSched *const sched = ms_sched_if_any();
  if (sched == NULL || sched->current == NULL) {
    return false;
  }
  const uintptr_t low = sched->current->unwind.stack_low;
  return low != 0 && address < low + TSK_GUARD_PAGE && address + TSK_OVERFLOW_REACH >= low;
}

/* ---- ready ring ---- */

static void tsk_ready_room(MsSched *sched) {
  if (sched->ready_len == sched->ready_cap) {
    const size_t old_capacity = sched->ready_cap;
    sched->ready_cap = old_capacity == 0 ? TSK_MIN_READY : old_capacity * 2;
    sched->ready = ms_realloc(sched->ready, sched->ready_cap * sizeof *sched->ready);
    for (size_t i = 0; i < sched->ready_head; i++) {
      sched->ready[old_capacity + i] = sched->ready[i];
    }
  }
}

void ms_task_enqueue(MsSched *sched, MsTask *task) {
  tsk_ready_room(sched);
  sched->ready[(sched->ready_head + sched->ready_len) % sched->ready_cap] = task->handle;
  sched->ready_len++;
}

static void tsk_enqueue_front(MsSched *sched, MsTask *task) {
  tsk_ready_room(sched);
  sched->ready_head = (sched->ready_head + sched->ready_cap - 1) % sched->ready_cap;
  sched->ready[sched->ready_head] = task->handle;
  sched->ready_len++;
}

static bool tsk_dequeue(MsSched *sched, MsTaskHandle *handle) {
  if (sched->ready_len == 0) {
    return false;
  }
  *handle = sched->ready[sched->ready_head];
  sched->ready_head = (sched->ready_head + 1) % sched->ready_cap;
  sched->ready_len--;
  return true;
}

/* ---- switching ---- */

static void tsk_reap(MsSched *sched) {
  if (sched->zombie_stack != NULL) {
    ms_stacks_release(&sched->stacks, sched->zombie_stack, sched->zombie_stack_length);
    sched->zombie_stack = NULL;
    sched->zombie_stack_length = 0;
  }
  if (sched->zombie_task != NULL) {
    MsTask *const task = sched->zombie_task;
    sched->zombie_task = NULL;
    tsk_free(sched, task);
  }
}

static void tsk_refresh_cancel(MsTask *task) {
  MsUnwind *const unwind = &task->unwind;
  uint8_t flag = 0;
  if (atomic_load_explicit(&unwind->hdr.shield, memory_order_relaxed) == 0) {
    const uint8_t stop = ms_sched_stop_request();
    flag = stop > unwind->task_cancel ? stop : unwind->task_cancel;
  }
  atomic_store_explicit(&unwind->hdr.cancel, flag, memory_order_relaxed);
}

static void tsk_publish_region(MsTask *task) {
  if (task->stack == NULL) {
    return;
  }
  for (uint32_t k = 0; k <= task->segment; k++) {
    uint8_t *const base = k == 0 ? task->stack : task->extra->segments.ptr[k - 1];
    uintptr_t limit = task->unwind.hdr.limit;
    if (k != task->segment) {
      const uintptr_t top = k == 0 ? ms_stack_top(base, task->stack_length) : (uintptr_t)base + MS_STACK_SLOT;
      limit = ms_stack_limit((uintptr_t)base + MS_STACK_GUARD, top);
    }
    ms_stack_publish(base, &task->unwind.hdr, limit);
  }
}

static void tsk_service(MsSched *sched) {
  if (sched->starts_queued) {
    sched->starts_queued = false;
    if (sched->hooks.start_queued != NULL) {
      sched->hooks.start_queued();
    }
  }
  if (ms_sched_stop_request() != 0) {
    (void)ms_park_cancel_all(sched);
  }
  if (sched->kills.heap.len != 0 || sched->timers.heap.len != 0 || sched->external.heap.len != 0) {
    if (sched->timer_round > sched->ready_len) {
      sched->timer_round = sched->ready_len;
    }
    sched->timer_round = sched->timer_round > 0 ? sched->timer_round - 1 : 0;
    if (sched->timer_round == 0) {
      ms_park_expire(sched, ms_sched_now());
      sched->timer_round = sched->ready_len;
    }
  }
  if (ms_isolate_has_mail()) {
    (void)ms_park_drain_mail(sched);
  }
  sched->switches_since_poll++;
  if (sched->fd_waiting != 0 && sched->switches_since_poll >= TSK_POLL_EVERY) {
    sched->switches_since_poll = 0;
    ms_park_poll(sched, 0);
  }
}

void ms_task_switch_away(MsSched *sched) {
  MsTask *const current = sched->current;
  if (current->on_park != NULL && current->state == MS_STATE_WAITING && !ms_task_shielded(current)) {
    void (*const on_park)(void *) = current->on_park;
    void *const arg = current->on_park_arg;
    current->on_park = NULL;
    current->on_park_arg = NULL;
    on_park(arg);
  }
  tsk_service(sched);
  for (;;) {
    MsTaskHandle handle = 0;
    if (!tsk_dequeue(sched, &handle)) {
      ms_park_idle(sched);
      continue;
    }
    MsTask *const next = ms_task_lookup(sched, handle);
    if (next == NULL || next->state != MS_STATE_READY) {
      continue;
    }
    next->state = MS_STATE_RUNNING;
    if (next == current) {
      return;
    }
    tsk_publish_region(next);
    tsk_refresh_cancel(next);
    sched->current = next;
    ms_sched_publish(sched, next);
    ms_ctx_teb_stack(current->teb);
    ms_ctx_switch(&current->sp, next->sp, next->teb);
    tsk_reap(sched);
    return;
  }
}

void ms_task_yield(void) {
  MsSched *const sched = ms_sched();
  MsTask *const current = ms_task_running();
  current->state = MS_STATE_READY;
  ms_task_enqueue(sched, current);
  ms_task_switch_away(sched);
}

/* ---- entry & finish ---- */

static void tsk_run_entry(MsSched *sched, MsTask *task) {
  const MsTaskEntry entry = task->entry;
  task->entry = NULL;
  if ((task->flags & MS_TASK_FLAG_DETACHED) != 0) {
    entry(task->argument);
    return;
  }
  const MsGuardStatus status = ms_guard_call(entry, task->argument, &task->message);
  task->outcome = (uint8_t)status;
  if (status == MS_GUARD_FAULT && (task->flags & MS_TASK_FLAG_FATAL) != 0 && sched->hooks.task_fault != NULL) {
    sched->hooks.task_fault(&task->message);
  }
}

static void tsk_finish(MsSched *sched, MsTask *task) {
  task->state = MS_STATE_DONE;
  sched->zombie_stack = task->stack;
  sched->zombie_stack_length = task->stack_length;
  task->stack = NULL;
  if (task->extra != NULL) {
    for (size_t i = 0; i < task->extra->segments.len; i++) {
      ms_stacks_release(&sched->stacks, task->extra->segments.ptr[i], MS_STACK_SLOT);
    }
    task->extra->segments.len = 0;
  }
  if ((task->flags & MS_TASK_FLAG_DETACHED) != 0) {
    sched->zombie_task = task;
  } else if (task->joiner != 0) {
    MsTask *const joiner = ms_task_lookup(sched, task->joiner);
    if (joiner != NULL) {
      ms_park_wake(sched, joiner, 0);
    }
  }
  ms_task_switch_away(sched);
}

static void tsk_main(void) {
  MsSched *const sched = ms_sched();
  tsk_reap(sched);
  MsTask *const task = sched->current;
  tsk_run_entry(sched, task);
  tsk_finish(sched, task);
  sched->hooks.fault(MS_FAULT_KIND_FAULT, "runtime invariant: a finished task was resumed");
  for (;;) {
  }
}

/* ---- spawning ---- */

MsTaskHandle ms_task_spawn(MsTaskEntry entry, void *arg, uint32_t flags, size_t stack_bytes, MsTaskStatus *status) {
  MsSched *const sched = ms_sched();
  MsTask *const spawner = ms_task_running();
  const uint64_t capture = spawner->capture;
  const bool born_shielded = ms_task_shielded(spawner);
  const size_t length = stack_bytes == MS_TASK_ROOT_STACK ? MS_STACK_REGION : MS_STACK_SLOT;
  uint8_t *base = NULL;
  MsStackBounds bounds = {0};
  if (!ms_stacks_acquire(&sched->stacks, length, &base)) {
    *status = MS_TASK_NO_STACK;
    return 0;
  }
  if (!ms_stack_prepare(base, length, tsk_main, &bounds)) {
    ms_stacks_release(&sched->stacks, base, length);
    *status = MS_TASK_NO_STACK;
    return 0;
  }
  MsTask *const task = tsk_new(sched);
  task->stack = base;
  task->stack_length = length;
  task->entry = entry;
  task->argument = arg;
  task->capture = capture;
  task->sp = bounds.sp;
  task->unwind.stack_low = bounds.low;
  task->unwind.stack_high = bounds.high;
  task->unwind.hdr.limit = ms_stack_limit(bounds.low, bounds.high);
  if ((flags & MS_SPAWN_DETACHED) != 0) {
    task->flags |= MS_TASK_FLAG_DETACHED;
  }
  if ((flags & MS_SPAWN_FATAL) != 0) {
    task->flags |= MS_TASK_FLAG_FATAL;
  }
  if (born_shielded) {
    task->flags |= MS_TASK_FLAG_BORN_SHIELDED;
  }
  task->teb[0] = bounds.high;
  task->teb[1] = bounds.high - MS_STACK_INITIAL_COMMIT;
  task->teb[2] = (uintptr_t)base;
  if ((flags & MS_SPAWN_FRONT) != 0) {
    tsk_enqueue_front(sched, task);
  } else {
    ms_task_enqueue(sched, task);
  }
  *status = MS_TASK_OK;
  return task->handle;
}

uint64_t ms_task_capture(void) { return ms_task_running()->capture; }
void ms_task_set_capture(uint64_t capture) { ms_task_running()->capture = capture; }
MsTaskHandle ms_task_current(void) { return ms_task_running()->handle; }

size_t ms_task_count(void) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  return sched->live - sched->waiting_roots;
}

/* ---- cancel & join ---- */

void ms_task_cancel(MsTaskHandle handle) {
  MsSched *const sched = ms_sched();
  MsTask *const current = ms_task_running();
  MsTask *const task = ms_task_lookup(sched, handle);
  if (task == NULL || task->state == MS_STATE_DONE) {
    return;
  }
  if (task == current) {
    ms_cancel_set_task(1);
  } else {
    task->unwind.task_cancel = 1;
    tsk_refresh_cancel(task);
  }
  if (task->state == MS_STATE_WAITING && !ms_task_shielded(task)) {
    ms_park_wake(sched, task, MS_WAIT_CANCELLED);
  }
}

MsTaskStatus ms_task_join(MsTaskHandle handle, uint8_t *outcome, MsFaultText *message) {
  MsSched *const sched = ms_sched();
  MsTask *const current = ms_task_running();
  *message = (MsFaultText){0};
  MsTask *const task = ms_task_lookup(sched, handle);
  if (task == NULL) {
    return MS_TASK_NO_SUCH_TASK;
  }
  if ((task->flags & MS_TASK_FLAG_DETACHED) != 0) {
    return MS_TASK_DETACHED;
  }
  if (task == current) {
    return MS_TASK_SELF;
  }
  if (task->joiner != 0) {
    return MS_TASK_ALREADY_JOINED;
  }
  if (task->state != MS_STATE_DONE) {
    if (ms_cancel_flag() != 0) {
      *outcome = TSK_OUTCOME_CANCELLED;
      return MS_TASK_OK;
    }
    task->joiner = current->handle;
    current->wait_events = 0;
    current->state = MS_STATE_WAITING;
    ms_task_switch_away(sched);
    task->joiner = 0;
    if (current->wait_result == MS_WAIT_CANCELLED && task->state != MS_STATE_DONE) {
      *outcome = TSK_OUTCOME_CANCELLED;
      return MS_TASK_OK;
    }
  }
  *outcome = task->outcome;
  *message = task->message;
  task->message = (MsFaultText){0};
  tsk_free(sched, task);
  return MS_TASK_OK;
}

/* ---- limits, inspection & fields ---- */

int64_t ms_task_read_limit(int64_t timeout_ns) {
  MsTask *const task = ms_task_running();
  const int64_t previous = task->read_limit;
  const int64_t add = timeout_ns > 0 ? timeout_ns : 0;
  const int64_t now = ms_sched_now();
  const int64_t limit = now > INT64_MAX - add ? INT64_MAX : now + add;
  task->read_limit = limit < previous ? limit : previous;
  return previous;
}

void ms_task_read_limit_restore(int64_t previous) { ms_task_running()->read_limit = previous; }

bool ms_task_read_whole(bool on) {
  MsTask *const task = ms_task_running();
  const bool previous = task->read_whole;
  task->read_whole = on;
  return previous;
}

bool ms_task_reads_whole(void) { return ms_task_running()->read_whole; }
bool ms_task_read_limit_passed(void) { return ms_task_running()->read_limit <= ms_sched_now(); }

void ms_task_limit_current_at(int64_t at_ns) {
  MsTask *const task = ms_task_running();
  task->kill_at = MS_NO_DEADLINE;
  if (at_ns >= 0 && at_ns != MS_NO_DEADLINE) {
    ms_park_arm_kill(ms_sched(), task, at_ns);
  }
}

static bool tsk_stalled(const MsSched *sched, const MsTask *task) {
  if (task->state == MS_STATE_DONE) {
    return true;
  }
  if (task->state != MS_STATE_WAITING || task->deadline != MS_NO_DEADLINE || task->kill_at != MS_NO_DEADLINE) {
    return false;
  }
  if (task->wait_token == 0) {
    return task->wait_events == 0;
  }
  return !ms_token_is_remote(sched, task->wait_token);
}

bool ms_task_others_stalled(void) {
  MsSched *const sched = ms_sched();
  const MsTask *const current = ms_task_running();
  if (sched->live - sched->waiting_roots > TSK_STOPPED_LOOK) {
    return false;
  }
  for (size_t i = 0; i < sched->slots.len; i++) {
    const MsTask *const task = sched->slots.ptr[i].task;
    if (task != NULL && task != current && !tsk_stalled(sched, task)) {
      return false;
    }
  }
  return true;
}

MS_LIST_DEFINE(TskHandleList, tsk_handle_list, MsTaskHandle)

static void tsk_collect_live(const MsSched *sched, TskHandleList *handles) {
  for (size_t i = 0; i < sched->slots.len; i++) {
    const MsTask *const task = sched->slots.ptr[i].task;
    if (task != NULL && task != sched->current && task != sched->main_task &&
        (task->flags & MS_TASK_FLAG_THREAD) == 0 && task->state != MS_STATE_DONE) {
      tsk_handle_list_push(handles, task->handle);
    }
  }
}

void ms_task_unwind_others(void) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  for (unsigned round = 0; round < TSK_UNWIND_ROUNDS; round++) {
    TskHandleList handles = {0};
    tsk_collect_live(sched, &handles);
    if (handles.len == 0) {
      tsk_handle_list_free(&handles);
      return;
    }
    for (size_t i = 0; i < handles.len; i++) {
      ms_task_cancel(handles.ptr[i]);
    }
    tsk_handle_list_free(&handles);
    ms_task_yield();
  }
}

MsTaskStatus ms_task_run_main(MsTaskEntry entry, void *arg, uint32_t flags, uint8_t *outcome, MsFaultText *message) {
  MsSched *const sched = ms_sched();
  (void)ms_task_running();
  MsTaskStatus status = MS_TASK_OK;
  const MsTaskHandle handle = ms_task_spawn(entry, arg, flags, MS_TASK_ROOT_STACK, &status);
  if (handle == 0) {
    return status;
  }
  sched->main_task = ms_task_lookup(sched, handle);
  ms_shield_enter();
  sched->waiting_roots++;
  status = ms_task_join(handle, outcome, message);
  sched->waiting_roots--;
  ms_shield_exit();
  return status;
}

static inline MS_ALWAYS_INLINE MsTask *tsk_of(MsTaskHandle handle) {
  MsSched *const sched = ms_sched();
  MsTask *const running = sched->current;
  return running != NULL && running->handle == handle ? running : ms_task_lookup(sched, handle);
}

MS_ALWAYS_INLINE uint32_t ms_task_started_head(MsTaskHandle handle) {
  const MsTask *const task = tsk_of(handle);
  return task == NULL ? 0 : task->started_head;
}

MS_ALWAYS_INLINE uint32_t ms_task_started_swap(MsTaskHandle handle, uint32_t head) {
  MsTask *const task = tsk_of(handle);
  if (task == NULL) {
    return 0;
  }
  const uint32_t previous = task->started_head;
  task->started_head = head;
  return previous;
}

int64_t ms_task_defer_deadline(void) {
  const MsTask *const task = ms_sched()->current;
  return task == NULL || task->defer_at == 0 ? MS_NO_DEADLINE : task->defer_at;
}

int64_t ms_task_set_defer_deadline(int64_t at_ns) {
  MsTask *const task = ms_sched()->current;
  if (task == NULL) {
    return MS_NO_DEADLINE;
  }
  const int64_t previous = task->defer_at == 0 ? MS_NO_DEADLINE : task->defer_at;
  task->defer_at = at_ns == MS_NO_DEADLINE ? 0 : at_ns;
  return previous;
}

void *ms_task_watch(void) { return ms_sched()->current == NULL ? NULL : ms_sched()->current->watch; }

void *ms_task_set_watch(void *watch) {
  MsTask *const task = ms_sched()->current;
  if (task == NULL) {
    return NULL;
  }
  void *const previous = task->watch;
  task->watch = watch;
  return previous;
}

void *ms_task_taken(void) { return ms_sched()->current == NULL ? NULL : ms_sched()->current->taken; }

void ms_task_set_taken(void *taken) {
  MsTask *const task = ms_sched()->current;
  if (task != NULL) {
    task->taken = taken;
  }
}

void ms_task_on_park(void (*callback)(void *), void *arg) {
  MsTask *const task = ms_sched()->current;
  if (task != NULL) {
    task->on_park = callback;
    task->on_park_arg = arg;
  }
}

/* ---- exported task ABI ---- */

int64_t msrt_task_read_limit(int64_t timeout_ns) { return ms_task_read_limit(timeout_ns); }
int64_t msrt_task_read_whole(int64_t on) { return ms_task_read_whole(on != 0) ? 1 : 0; }
void msrt_task_read_limit_restore(int64_t previous) { ms_task_read_limit_restore(previous); }

void msrt_task_grow(void (*shim)(void *), void *block) {
  if (ms_task_grow(shim, block) != MS_TASK_OK) {
    ms_fault_text(MS_FAULT_KIND_STACK_OVERFLOW, tsk_depth_message);
  }
}

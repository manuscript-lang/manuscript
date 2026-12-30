/* scheduler.h: the scheduler's records, shared by task.c, park.c, and unwind.c:
 * nothing outside the scheduler includes it; the rest of the runtime uses task.h.
 *
 * One scheduler per thread (an isolate), reached through ms_sched(). Its state is plain tables indexed by small
 * integers, so a switch touches a few cache lines and a parked task is a record plus table entries:
 *
 *   slots[]       handle table: slot -> record and generation        (16 bytes per task, ever)
 *   ready         ring of runnable handles                           ( 8 bytes per runnable task)
 *   timers        heap of (deadline, handle)                         (16 bytes per timed wait)
 *   fd_queues[]   per descriptor: first and last waiter              ( 8 bytes per descriptor ever waited on)
 *   waiters[]     waiter nodes, doubly linked per descriptor         (32 bytes per task on a descriptor)
 *   tokens[]      one-shot park slots                                (32 bytes per token)
 */
#ifndef MS_RUNTIME_CORE_SCHEDULER_H
#define MS_RUNTIME_CORE_SCHEDULER_H

#include <stdatomic.h>

#include "abi/layout.h"
#include "base/desc.h"
#include "base/list.h"
#include "base/safe.h"
#include "runtime/core/task.h"

/* ---- timers (park.c) ---- */

/* What a timer does when it fires: wake a parked task, cancel a task whose time limit passed, or end a promise's
 * sleep or limit (promise_timer_fire). */
typedef enum MsTimerKind { MS_TIMER_WAKE = 0, MS_TIMER_KILL = 1, MS_TIMER_PROMISE = 2 } MsTimerKind;

typedef struct MsTimer {
  int64_t deadline;
  uint64_t handle;
  MsTimerKind kind;
} MsTimer;

MS_LIST_DEFINE(MsTimerList, ms_timer_list, MsTimer)

typedef struct MsTimers {
  MsTimerList heap;
} MsTimers;

void ms_timers_push(MsTimers *timers, MsTimer timer) MS_NONNULL;
bool ms_timers_peek(const MsTimers *timers, MsTimer *out) MS_NONNULL;
void ms_timers_pop(MsTimers *timers) MS_NONNULL;
void ms_timers_retain(MsTimers *timers, bool (*keep)(void *context, MsTimer timer), void *context)
    MS_NONNULL_ARGS(1, 2);
void ms_timers_free(MsTimers *timers) MS_NONNULL;

/* ---- context & stacks (context.c) ---- */

#define MS_CTX_TEB_WORDS 3
#define MS_STACK_INITIAL_COMMIT ((size_t)8192)

typedef void (*MsCtxEntry)(void);

void ms_ctx_switch(uintptr_t *save, uintptr_t next, const uintptr_t *teb) MS_NONNULL_ARGS(1);
void ms_ctx_call_on_stack(uintptr_t top, void (*function)(void *), void *argument, uintptr_t *save,
                          const uintptr_t *teb) MS_NONNULL_ARGS(2, 4);
uintptr_t ms_ctx_initial_sp(uint8_t *top, MsCtxEntry entry) MS_NONNULL;
/* Runs `function(argument)` on the committed stack slot at `base` (MS_STACK_SLOT long) and returns to this stack. */
void ms_ctx_run_on_slot(uint8_t *base, void (*function)(void *), void *argument) MS_NONNULL_ARGS(1, 2);
void ms_ctx_teb_stack(uintptr_t out[MS_CTX_TEB_WORDS]) MS_NONNULL;

typedef struct MsStackEntry {
  uint8_t *base;
  size_t length;
} MsStackEntry;

MS_LIST_DEFINE(MsStackPool, ms_stack_pool, MsStackEntry)
MS_LIST_DEFINE(MsRegionList, ms_region_list, uint8_t *)

typedef struct MsStacks {
  MsStackPool pool;
  size_t pool_clean;
  uint8_t *carve;
  uint8_t *carve_end;
  MsRegionList regions;
} MsStacks;

typedef struct MsStackBounds {
  uintptr_t low;
  uintptr_t high;
  uintptr_t sp;
} MsStackBounds;

MS_NODISCARD bool ms_stacks_acquire(MsStacks *stacks, size_t length, uint8_t **base) MS_NONNULL;
void ms_stacks_release(MsStacks *stacks, uint8_t *base, size_t length) MS_NONNULL;
void ms_stacks_trim(MsStacks *stacks, size_t warm) MS_NONNULL;
void ms_stacks_destroy(MsStacks *stacks) MS_NONNULL;
uintptr_t ms_stack_top(const uint8_t *base, size_t length);
MS_NODISCARD bool ms_stack_commit_top(uint8_t *base, size_t length) MS_NONNULL;
MS_NODISCARD bool ms_stack_prepare(uint8_t *base, size_t length, MsCtxEntry entry, MsStackBounds *bounds) MS_NONNULL;
uintptr_t ms_stack_limit(uintptr_t low, uintptr_t high);
void ms_stack_publish(uint8_t *inside, void *header, uintptr_t limit) MS_NONNULL_ARGS(1);

/* ---- unstarted-work queues (queue.c) ---- */

MS_NODISCARD bool ms_queue_push(uint32_t isolate, uint64_t id, void *work, bool aged, uint64_t *sequence)
    MS_NONNULL_ARGS(5);
MS_NODISCARD bool ms_queue_push_local(uint32_t isolate, uint64_t id, void *work, uint64_t *sequence) MS_NONNULL_ARGS(4);
MS_NODISCARD bool ms_queue_remove_local(uint32_t isolate, uint64_t id, uint64_t sequence);
MS_NODISCARD bool ms_queue_remove(uint32_t isolate, uint64_t id, uint64_t sequence);
bool ms_queue_due(uint32_t isolate, int64_t now_ns, int64_t beat_ns);
MS_NODISCARD bool ms_queue_steal(uint32_t isolate, int64_t now_ns, int64_t beat_ns, uint64_t *id, void **work,
                                 int64_t *oldest_out) MS_NONNULL_ARGS(4, 5);
size_t ms_queue_length(uint32_t isolate);
void ms_queue_release(uint32_t isolate, void (*drop)(void *work));

enum {
  MS_STATE_READY = 0,
  MS_STATE_RUNNING = 1,
  MS_STATE_WAITING = 2,
  MS_STATE_DONE = 3,
};

enum {
  MS_TASK_FLAG_DETACHED = 1,
  MS_TASK_FLAG_FATAL = 2,
  MS_TASK_FLAG_BORN_SHIELDED = 16, /* started while its spawner was shielded: the sweep does not cancel its parks */
  MS_TASK_FLAG_THREAD = 8, /* the record of the thread's own flow of control, not a task anything can cancel */
};

/* Slot of the waiter list nodes: index + 1, 0 ends a list. */
typedef uint32_t MsNode;

MS_LIST_DEFINE(MsSegmentList, ms_segment_list, uint8_t *)

/* Stack segments a task grew into (ms_task_grow); allocated on the first grow. */
typedef struct MsTaskExtra {
  MsSegmentList segments; /* slot bases in order; kept until the task ends, so a loop at a boundary allocates nothing */
} MsTaskExtra;

typedef struct MsParkedDrop {
  void (*run)(uint8_t *block);
  uint8_t *block;
} MsParkedDrop;

typedef struct MsObjDropState {
  uint32_t depth;
  MsObj *pending;
} MsObjDropState;

typedef struct MsDropQueueState {
  uint32_t depth;
  bool draining;
  MsParkedDrop *pending;
  size_t count;
  size_t capacity;
} MsDropQueueState;

/* The record of one task. `unwind` is first: generated code reaches its header through the region cell. */
typedef struct MsTask {
  MsUnwind unwind;
  uintptr_t sp; /* saved stack pointer while switched out */
  MsTaskHandle handle;
  MsTaskHandle joiner; /* the task joining this one, or 0 */
  uint64_t wait_token; /* the token this task is parked on, its own wait word (ms_task_park_word), or 0 */
  uint8_t *stack; /* start of the slot, guard included; NULL for the thread's own flow */
  size_t stack_length;
  MsTaskEntry entry;
  void *argument;
  int64_t deadline; /* when the park times out, or MS_NO_DEADLINE */
  int64_t read_limit; /* every park ends by then (ms_task_read_limit), or MS_NO_DEADLINE */
  bool read_whole; /* the task is reading a stream to its end (ms_task_read_whole): a regular file comes in one piece */
  uint64_t capture; /* the test output capture this task prints to, or 0; spawned tasks inherit it */
  int64_t kill_at; /* when the task is cancelled for running too long, or MS_NO_DEADLINE */
  MsFaultText message; /* the fault message of a joinable task, until joined */
  MsTaskExtra *extra; /* owned, or NULL: stack segments */
  uint32_t wait_result;
  uint32_t wait_events;
  int32_t wait_fd;
  MsNode wait_node; /* this task's waiter node on wait_fd */
  void *watch; /* see ms_task_set_watch */
  void (*on_park)(void *); /* one-shot hook invoked on the next unshielded park (ms_task_on_park), or NULL */
  void *on_park_arg;
  int64_t defer_at; /* deadline of the deferred promise this task runs, 0 when none */
  uint32_t started_head; /* first promise this task started (row + 1), 0 for none */
  uint32_t segment; /* the segment the task runs on: 0 is the home slot, k is segments[k - 1] */
  uint8_t state;
  uint8_t outcome;
  uint8_t flags;
  bool wait_remote; /* the park on its own wait word is ended by another thread's event */
  uintptr_t teb[MS_CTX_TEB_WORDS]; /* the TEB stack words while switched out (zeros off Windows) */
  MsObjDropState obj_drops;
  MsDropQueueState drop_queue;
  int64_t prof_fn; /* active function id for `ms bench --profile`, 0 when outside profiled code */
} MsTask;

typedef struct MsTaskSlot {
  MsTask *task; /* NULL while the slot is free */
  uint32_t generation;
} MsTaskSlot;

/* A task parked on a descriptor. */
typedef struct MsWaiter {
  uint64_t owner; /* the task's handle */
  uint32_t events; /* MS_WAIT_READ, MS_WAIT_WRITE */
  int32_t fd;
  MsNode next; /* toward the newest, or the next free node */
  MsNode prev; /* toward the oldest */
} MsWaiter;

typedef struct MsFdQueue {
  MsNode oldest;
  MsNode newest;
} MsFdQueue;

/* One-shot park slot; its id is `isolate << 52 | generation << 32 | (index + 1)`. */
typedef struct MsToken {
  uint64_t waiter; /* handle of the task parked on it, or 0 */
  uint32_t generation;
  bool live;
  bool remote; /* expects a post from another thread that has not arrived */
  bool has_post;
} MsToken;

#define MS_TOKEN_GENERATION_MASK 0xfffffu /* 20 bits; the id's top 12 name the isolate */
#define MS_WAIT_WORD_TASK (UINT64_C(1) << 63)

MS_LIST_DEFINE(MsSlotList, ms_slot_list, MsTaskSlot)
MS_LIST_DEFINE(MsWaiterList, ms_waiter_list, MsWaiter)
MS_LIST_DEFINE(MsFdQueueList, ms_fd_queue_list, MsFdQueue)
MS_LIST_DEFINE(MsTokenList, ms_token_list, MsToken)
MS_LIST_DEFINE(MsIndexList, ms_index_list, uint32_t)

typedef struct MsSched {
  MsSchedHooks hooks;
  bool polled; /* the thread has a reactor: its tasks can park */
  MsTask *current;
  MsTask *main_task;
  uint32_t isolate; /* registry index carried in token ids */
  _Atomic uint8_t stop_request; /* a stop aimed at this scheduler, 0 when none; set from any thread */
  _Atomic(MsTaskHdr *) published_hdr; /* the running task's header, for a stop raised from another thread */
  bool starts_queued; /* ms_sched_note_queued: the hooks' start_queued runs at the next switch */
  bool draining_mail; /* re-entrancy guard around ms_park_drain_mail */

  MsSlotList slots; /* the handle table */
  MsIndexList free_slots; /* indices of free slots */
  size_t live; /* tasks that exist */
  size_t waiting_roots; /* flows that only wait for the isolate's main task */

  uint64_t *ready; /* ring buffer of runnable handles */
  size_t ready_head;
  size_t ready_len;
  size_t ready_cap;

  MsTimers timers; /* park deadlines, task time limits, promise sleeps and limits */
  size_t timer_limit;
  size_t timer_round; /* switches left in the round that began at the last timer check */
  uint32_t switches_since_poll;

  MsFdQueueList fd_queues; /* by descriptor */
  MsWaiterList waiters;
  MsNode waiter_free; /* head of the free node list */
  size_t fd_waiting; /* tasks parked on a descriptor */

  MsStacks stacks;
  uint8_t *zombie_stack; /* the finished task's stack, released once its successor runs */
  uint8_t *poll_stack; /* a slot the I/O poll runs on, so a parked task's stack keeps only its own frames */
  size_t zombie_stack_length;
  MsTask *zombie_task; /* the finished task's record, freed the same way */
  MsTask *
      spare_tasks; /* finished records kept for the next task, chained through `argument`; their lists keep their buffers */
  size_t spare_count;

  MsTokenList tokens;
  MsIndexList free_tokens;
  size_t remote_tokens; /* live tokens, and parks on a wait word, still expecting a post from another thread */
} MsSched;

/* This thread's scheduler; NULL until the first ms_sched. Read through ms_sched, which creates it. */
extern _Thread_local MsSched *ms_thread_sched;
/* Creates this thread's scheduler. */
MsSched *ms_sched_create(void) MS_RETURNS_NONNULL;
/* The running task of `sched`, creating the record of the thread's own flow on first use. */
MsTask *ms_task_running_slow(MsSched *sched) MS_RETURNS_NONNULL;

/* This thread's scheduler, created on first use. Inline: every cleanup, shield and guard call starts here. */
MS_RETURNS_NONNULL static inline MsSched *ms_sched(void) {
  MsSched *const sched = ms_thread_sched;
  return sched != NULL ? sched : ms_sched_create();
}
/* This thread's scheduler if one exists, else NULL. */
static inline MsSched *ms_sched_if_any(void) { return ms_thread_sched; }
/* The running task; creates the record of the thread's own flow on first use. */
MS_RETURNS_NONNULL static inline MsTask *ms_task_running(void) {
  MsSched *const sched = ms_sched();
  MsTask *const current = sched->current;
  return current != NULL ? current : ms_task_running_slow(sched);
}
/* Frees a record, its segments and buffers; its stacks go to the pool. The slot is the caller's to clear. */
void ms_task_destroy(MsSched *sched, MsTask *task) MS_NONNULL;
/* Frees every record kept by ms_task_recycle. */
void ms_task_spares_free(MsSched *sched) MS_NONNULL;
/* Retires a finished record: keeps it (with the buffers of its cleanup, guard and equality lists) for the next task
 * when there are few kept, else destroys it. */
void ms_task_recycle(MsSched *sched, MsTask *task) MS_NONNULL;
/* The record behind `handle`, or NULL. */
MsTask *ms_task_lookup(const MsSched *sched, MsTaskHandle handle);
/* Makes `task` the running task's header a remote stop raises its cancel flag on (see ms_sched_stop_remote), then
 * applies a stop that arrived since the flag was last refreshed. */
void ms_sched_publish(MsSched *sched, MsTask *task) MS_NONNULL;
/* The stop request aimed at this thread's scheduler (SIGINT, SIGTERM, a parent's cancel), 0 when none. */
uint8_t ms_sched_stop_request(void);

/* Whether `task` is inside a cancellation shield: a cancel then leaves it parked. */
static inline bool ms_task_shielded(const MsTask *task) {
  return atomic_load_explicit(&task->unwind.hdr.shield, memory_order_relaxed) > 0;
}

/* ---- park.c: waiting, timers, wake-ups ---- */

void ms_park_wake(MsSched *sched, MsTask *task, uint32_t result);
void ms_park_set_deadline(MsSched *sched, MsTask *task, int64_t at_ns);
bool ms_park_drain_mail(MsSched *sched);
MS_NODISCARD bool ms_park_watch(MsSched *sched, MsTask *task, int fd, uint32_t events, bool *ready_now);
void ms_park_expire(MsSched *sched, int64_t now);
bool ms_park_cancel_all(MsSched *sched);
void ms_park_poll(MsSched *sched, int64_t timeout_ns);
void ms_park_idle(MsSched *sched);
void ms_park_rearm(MsSched *sched, int fd);
void ms_park_free(MsSched *sched);
void ms_park_arm_kill(MsSched *sched, MsTask *task, int64_t at_ns);

/* ---- tokens (park.c) ---- */

void ms_token_abandon(MsSched *sched, MsTask *task);
void ms_token_free_all(MsSched *sched);
bool ms_token_is_remote(const MsSched *sched, uint64_t id);

/* ---- task.c ---- */

void ms_task_switch_away(MsSched *sched);
void ms_task_enqueue(MsSched *sched, MsTask *task);

/* ---- the promise layer the scheduler calls (promise*.c, group.c) ---- */

void promise_end_started(uint64_t base);
bool promise_timer_live(uint64_t id, int64_t deadline);
void promise_timer_fire(uint64_t id, int64_t deadline);
void promise_mail(MsMail *mail);
void promise_discard_mail(MsMail *mail);
bool promise_idle_work(int64_t *wait_ns);
void promise_idle_over(void);
void promise_start_queued(void);
bool promise_work_pending(void);
bool ms_group_park_begin(uint64_t token);
bool ms_group_park_end(void);
void ms_promises_teardown(void);

#endif

/* task.h: cooperative stackful tasks, scheduler control, wait words, tokens, and msrt_task_* ABI. */
#ifndef MS_RUNTIME_CORE_TASK_H
#define MS_RUNTIME_CORE_TASK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/safe.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/unwind.h"

typedef uint64_t MsTaskHandle;
typedef void (*MsTaskEntry)(void *);

#define MS_WAIT_READ 1u
#define MS_WAIT_WRITE 2u
#define MS_WAIT_HUP 4u
#define MS_WAIT_TIMEOUT 8u
#define MS_WAIT_CANCELLED 16u
#define MS_WAIT_FAILED 64u
#define MS_WAIT_UNPOLLED 128u /* with the asked bits: the poller cannot watch the descriptor, so it reads as ready */
#define MS_WAIT_EDGE 256u /* wait for poller's next edge */

#define MS_SPAWN_DETACHED 1u
#define MS_SPAWN_FATAL 2u
#define MS_SPAWN_FRONT 4u
#define MS_TASK_ROOT_STACK ((size_t)256 << 20)

#define MS_TOKEN_REMOTE 1u
#define MS_NO_DEADLINE INT64_MAX

typedef enum MsTaskStatus {
  MS_TASK_OK = 0,
  MS_TASK_NO_SUCH_TASK,
  MS_TASK_DETACHED,
  MS_TASK_SELF,
  MS_TASK_ALREADY_JOINED,
  MS_TASK_NO_STACK,
  MS_TASK_STACK_OVERFLOW,
} MsTaskStatus;

/* ---- scheduler ---- */

/* Sets the scheduler hooks of a thread that has opened its reactor (ms_io_open), so its tasks can park. */
void ms_sched_set_hooks(const MsSchedHooks *hooks) MS_NONNULL;
void ms_sched_teardown(void);
void ms_sched_stop(uint8_t signal);
void ms_sched_set_stop_target(void);
void ms_sched_clear_stop_target(void);
void ms_sched_stop_remote(uint8_t signal);
uint32_t ms_sched_attach(MsWakeFn wake, void *argument);
int64_t ms_sched_now(void);

static inline int64_t ms_sched_deadline_after(int64_t timeout_ns) {
  if (timeout_ns < 0) return MS_NO_DEADLINE;
  const int64_t now = ms_sched_now();
  return now > INT64_MAX - timeout_ns ? INT64_MAX : now + timeout_ns;
}

void ms_sched_arm(uint64_t id, int64_t at_ns);
void ms_sched_note_queued(void);
void ms_sched_drain_mail(void);
bool ms_sched_can_park(void);

/* ---- tasks ---- */

/* 0 when no stack can be had for the task. */
MsTaskHandle ms_task_spawn(MsTaskEntry entry, void *arg, uint32_t flags, size_t stack_bytes) MS_NONNULL_ARGS(1);
MsTaskHandle ms_task_current(void);
size_t ms_task_count(void);
void ms_task_yield(void);

uint32_t ms_task_wait_fd(int fd, uint32_t events, int64_t timeout_ns);
uint32_t ms_task_wait_fd_at(int fd, uint32_t events, int64_t at_ns);
uint32_t ms_task_sleep(int64_t ns);
void ms_task_wake_fd(MsTaskHandle handle, int fd);
void ms_task_wake_fd_remote(uint32_t isolate, MsTaskHandle handle, int fd);
void ms_task_on_park(void (*callback)(void *), void *arg);

void ms_task_cancel(MsTaskHandle handle);
MsTaskStatus ms_task_join(MsTaskHandle handle, uint8_t *outcome, MsFaultText *message) MS_NONNULL_ARGS(2, 3);

int64_t ms_task_read_limit(int64_t timeout_ns);
void ms_task_read_limit_restore(int64_t previous);
uint64_t ms_task_capture(void);
void ms_task_set_capture(uint64_t capture);
bool ms_task_read_limit_passed(void);
bool ms_task_read_whole(bool on);
bool ms_task_reads_whole(void);
void ms_task_limit_current_at(int64_t at_ns);

uint32_t ms_task_started_head(MsTaskHandle handle);
uint32_t ms_task_started_swap(MsTaskHandle handle, uint32_t head);
int64_t ms_task_defer_deadline(void);
int64_t ms_task_set_defer_deadline(int64_t at_ns);
void *ms_task_watch(void);
void *ms_task_set_watch(void *watch);
void *ms_task_taken(void);
void ms_task_set_taken(void *taken);

bool ms_task_others_stalled(void);
void ms_task_unwind_others(void);
MsTaskStatus ms_task_run_main(MsTaskEntry entry, void *arg, uint32_t flags, uint8_t *outcome, MsFaultText *message)
    MS_NONNULL_ARGS(1, 4, 5);
bool ms_task_stack_overflow_at(uintptr_t address);
MsTaskStatus ms_task_grow(void (*shim)(void *), void *block) MS_NONNULL_ARGS(1);
void ms_stack_call(void (*fn)(void *), void *arg) MS_NONNULL_ARGS(1);
bool ms_stack_low(void);
void ms_task_publish_limit(void);

/* ---- wait words & tokens ---- */

uint64_t ms_task_wait_word(void);
uint32_t ms_task_park_word(int64_t at_ns, bool remote);
uint64_t ms_token_new(uint32_t flags);
/* Parks until the token is posted, the deadline passes or the task is cancelled: the MS_WAIT_* bits of the wake (0
 * for a post), or MS_WAIT_FAILED for a token that is gone or already has a waiter. */
uint32_t ms_token_park_at(uint64_t id, int64_t at_ns);
uint32_t ms_token_park(uint64_t id, int64_t timeout_ns);
/* Parks shielded from cancellation until the token is posted (or gone). */
void ms_token_park_shielded(uint64_t id);
void ms_token_post(uint64_t id);
void ms_token_free(uint64_t id);
/* A wake slot holds the token one task parks on while any thread may wake it. Arm it before checking what the wake
 * reports: a wake between the check and the park is kept by the token. Disarm after the park. */
uint64_t ms_wake_slot_arm(_Atomic(uint64_t) *slot);
void ms_wake_slot_wake(_Atomic(uint64_t) *slot);
void ms_wake_slot_disarm(_Atomic(uint64_t) *slot, uint64_t token);

/* ---- exported task ABI ---- */

void msrt_task_grow(void (*shim)(void *), void *block);

#endif

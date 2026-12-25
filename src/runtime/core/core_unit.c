/* Unit test of the pure data structures of runtime/core: the timer heap, the unstarted-work queue (and its owner against a thief), the frame tables, the record encoder and the release registry. */
#include <stdatomic.h>
#include <stdio.h>

#include "abi/layout.h"
#include "runtime/core/frames.h"
#include "runtime/core/isolate.h"
#include "runtime/core/scheduler.h"
#include "runtime/core/promise.h"
#include "runtime/core/unwind.h"
#include "runtime/core/fault.h"
#include "runtime/core/alloc.h"
#include "runtime/core/map.h"
#include "runtime/sys/sys.h"

static int failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

static bool keep_even(void *context, MsTimer timer) {
  (void)context;
  return timer.handle % 2 == 0;
}

static void test_timers(void) {
  MsTimers timers = {0};
  MsTimer top;
  CHECK(!ms_timers_peek(&timers, &top));
  for (uint64_t i = 0; i < 100; i++)
    ms_timers_push(&timers, (MsTimer){.deadline = (int64_t)((i * 37) % 101), .handle = i});
  ms_timers_retain(&timers, keep_even, NULL);
  int64_t previous = -1;
  size_t count = 0;
  while (ms_timers_peek(&timers, &top)) {
    CHECK(top.deadline >= previous && top.handle % 2 == 0);
    previous = top.deadline;
    ms_timers_pop(&timers);
    count++;
  }
  CHECK(count == 50);
  ms_timers_pop(&timers);
  ms_timers_free(&timers);
}

static int dropped = 0;
static void drop(void *work) {
  (void)work;
  dropped++;
}

static void test_queue(void) {
  int a;
  int b;
  int c;
  uint64_t id = 0;
  void *work = NULL;
  int64_t oldest = 0;
  uint64_t first = 0;
  uint64_t second = 0;
  uint64_t third = 0;
  CHECK(!ms_queue_push(0, 0, &a, false, &first));
  CHECK(!ms_queue_push(MS_MAX_ISOLATES, 1, &a, false, &first));
  CHECK(ms_queue_push(1, 1, &a, false, &first) && ms_queue_push(1, 2, &b, false, &second));
  CHECK(ms_queue_length(1) == 2 && !ms_queue_steal(1, 10, 5, &id, &work, &oldest) &&
        oldest == 10); /* the first look dates both */
  CHECK(ms_queue_push(1, 3, &c, false, &third));
  CHECK(second == first + 1 && third == first + 2);
  CHECK(!ms_queue_remove(1, 2, third)); /* the sequence of another entry never matches */
  CHECK(ms_queue_remove(1, 2, second) && !ms_queue_remove(1, 2, second));
  CHECK(!ms_queue_steal(1, 14, 5, &id, &work, &oldest) && oldest == 10); /* seen 4 ago, the beat is 5 */
  CHECK(ms_queue_steal(1, 15, 5, &id, &work, &oldest) && id == 1 && work == &a);
  CHECK(!ms_queue_remove(1, 1, first)); /* taken: its sequence is behind the head now */
  CHECK(!ms_queue_steal(1, 30, 100, &id, &work, &oldest) && oldest == 14 &&
        ms_queue_length(1) == 1); /* the third was first seen by the look at 14 */
  uint64_t sequence = 0;
  for (uint64_t i = 10; i < 60; i++) /* past the first capacity */
    CHECK(ms_queue_push(1, i, &a, i == 10, &sequence));
  CHECK(ms_queue_remove(1, 59, sequence) && ms_queue_push(1, 59, &a, false, &sequence)); /* found after a grow */
  CHECK(ms_queue_steal(1, 0, -1, &id, &work, NULL) && id == 3); /* any age */
  CHECK(ms_queue_steal(1, 31, 1000, &id, &work, NULL) && id == 10); /* pushed aged: taken at its first look */
  CHECK(!ms_queue_steal(1, 31, 1000, &id, &work, &oldest) && oldest == 31);
  ms_queue_release(1, drop);
  CHECK(dropped == 49 && ms_queue_length(1) == 0 && !ms_queue_steal(1, 40, -1, &id, &work, &oldest) &&
        oldest == INT64_MAX);
  /* An owner that pushes and removes with nobody looking: removed entries are counted until the ring fills, then
   * the owner drops them itself, so the count stays under one ring and a look finds nothing. */
  size_t most = 0;
  for (uint64_t i = 100; i < 1100; i++) {
    CHECK(ms_queue_push(1, i, &a, false, &sequence) && ms_queue_remove(1, i, sequence));
    most = ms_queue_length(1) > most ? ms_queue_length(1) : most;
  }
  CHECK(most <= 16 && !ms_queue_steal(1, 50, -1, &id, &work, &oldest) && oldest == INT64_MAX &&
        ms_queue_length(1) == 0);
  /* One entry stays while the owner churns behind it: the ring grows once instead of losing it. */
  uint64_t kept = 0;
  CHECK(ms_queue_push(1, 5000, &b, false, &kept));
  for (uint64_t i = 6000; i < 6100; i++)
    CHECK(ms_queue_push(1, i, &a, false, &sequence) && ms_queue_remove(1, i, sequence));
  CHECK(ms_queue_steal(1, 60, -1, &id, &work, NULL) && id == 5000 && work == &b && !ms_queue_remove(1, 5000, kept));
  ms_queue_release(1, NULL);
  /* Single-isolate local push/remove: head advances immediately on FIFO remove, and ring growth preserves live items. */
  for (uint64_t i = 1; i <= 100; i++) {
    CHECK(ms_queue_push_local(1, i, &a, &sequence) && ms_queue_remove_local(1, i, sequence));
    CHECK(ms_queue_length(1) == 0);
  }
  uint64_t seqs[40];
  for (uint64_t i = 0; i < 40; i++) CHECK(ms_queue_push_local(1, 7000 + i, &a, &seqs[i]));
  CHECK(ms_queue_length(1) == 40);
  /* Remove out of order, then confirm double-remove fails and release sees none remaining. */
  for (uint64_t i = 40; i > 0; i--) {
    CHECK(ms_queue_remove_local(1, 7000 + (i - 1), seqs[i - 1]));
    CHECK(!ms_queue_remove_local(1, 7000 + (i - 1), seqs[i - 1]));
  }
  dropped = 0;
  ms_queue_release(1, drop);
  CHECK(dropped == 0 && ms_queue_length(1) == 0);
}

/* Two functions given out of address order, as a linker may leave them; a line range and a name blob. */
/* An isolate about to sleep asks whether a push it missed is waiting: the entry is new, no look dated it, and the old
 * test (dating it first, then asking if it is older than the beat) answered no, so the sleep had no end. */
static void test_queue_due(void) {
  int a;
  uint64_t sequence = 0;
  uint64_t id = 0;
  void *work = NULL;
  int64_t oldest = 0;
  CHECK(!ms_queue_due(2, 100, 20));
  CHECK(ms_queue_push(2, 7, &a, false, &sequence));
  CHECK(ms_queue_due(2, 100, 20)); /* unseen */
  CHECK(ms_queue_due(2, 100, 20)); /* asking dates nothing */
  CHECK(!ms_queue_steal(2, 100, 20, &id, &work, &oldest) && oldest == 100);
  CHECK(!ms_queue_due(2, 110, 20)); /* seen 10 ago, the beat is 20: its look has a wait to sleep for */
  CHECK(ms_queue_due(2, 120, 20));
  CHECK(ms_queue_remove(2, 7, sequence) && !ms_queue_due(2, 500, 20));
  CHECK(!ms_queue_steal(2, 0, -1, &id, &work, NULL));
  ms_queue_release(2, NULL);
}

/* A wake for new work goes to a deep sleeper, not to a lower-numbered isolate that is already looking. Isolate
 * threads register in order, sleep, and the main thread wakes one. */
static atomic_int woken_isolate;
static atomic_int parked_count;
static atomic_bool wake_release;
static void note_wake(void *argument) { atomic_store(&woken_isolate, (int)(intptr_t)argument + 1); }

static void sleeper(void *looks) {
  const uint32_t index = ms_isolate_register(note_wake, (void *)(intptr_t)atomic_load(&parked_count));
  if (looks != NULL) ms_isolate_look_begin();
  CHECK(ms_isolate_idle_enter());
  atomic_fetch_add(&parked_count, 1);
  while (!atomic_load(&wake_release)) ms_sys_yield();
  if (looks != NULL) ms_isolate_look_end();
  ms_isolate_idle_leave();
  (void)index;
}

static void test_wake_skips_looker(void) {
  MsSysThread *const looker = ms_sys_thread_spawn(0, sleeper, &woken_isolate);
  while (atomic_load(&parked_count) < 1) ms_sys_yield();
  MsSysThread *const deep = ms_sys_thread_spawn(0, sleeper, NULL);
  while (atomic_load(&parked_count) < 2) ms_sys_yield();
  CHECK(looker != NULL && deep != NULL);
  CHECK(ms_isolate_wake_one(MS_NO_ISOLATE));
  CHECK(atomic_load(&woken_isolate) == 2); /* the second isolate, though the first has the lower bit */
  CHECK(ms_isolate_wake_one(MS_NO_ISOLATE)); /* only the looker left: it is woken rather than nobody */
  CHECK(atomic_load(&woken_isolate) == 1);
  atomic_store(&wake_release, true);
  ms_sys_thread_join(looker);
  ms_sys_thread_join(deep);
}

static void test_frames(void) {
  static const uint8_t strings[] = "\0a.ms\0first\0second";
  const MsFuncEntry funcs[] = {{.address = 0x2000, .size = 0x100, .name_offset = 12, .file_offset = 1, .line = 20},
                               {.address = 0x1000, .size = 0x100, .name_offset = 6, .file_offset = 1, .line = 10}};
  const MsLineEntry lines[] = {{.pc = 0x2000, .line = 21, .file_offset = UINT32_MAX},
                               {.pc = 0x1000, .line = 11, .file_offset = UINT32_MAX}};
  const MsTables tables = {.abi_version = 2,
                           .funcs = funcs,
                           .func_count = 2,
                           .lines = lines,
                           .line_count = 2,
                           .strings = strings,
                           .strings_len = sizeof strings};
  ms_frames_install(&tables);
  const MsTables *installed = ms_frames_tables();
  CHECK(installed != &tables); /* out of order: a sorted copy */
  CHECK(ms_frames_find_function(installed, 0x1000) == NULL); /* the call lies before the function */
  CHECK(ms_frames_find_function(installed, 0x1010) != NULL);
  CHECK(ms_frames_find_function(installed, 0x2010) != NULL);
  CHECK(ms_frames_find_function(installed, 0x9000) == NULL);
  ms_frames_release();
  CHECK(ms_frames_tables() == NULL);
}

/* A program built in two units passes one table block per unit; each names its own strings and scopes. */
static void test_frames_set(void) {
  static const uint8_t first_strings[] = "\0a.ms\0first\0inner";
  static const uint8_t second_strings[] = "\0b.ms\0second";
  const MsFuncEntry first_funcs[] = {
      {.address = 0x2000, .size = 0x100, .name_offset = 6, .file_offset = 1, .line = 20}};
  const MsLineEntry first_lines[] = {{.pc = 0x2000, .line = 21, .file_offset = UINT32_MAX},
                                     {.pc = 0x2040, .line = 5, .file_offset = UINT32_MAX}};
  const uint32_t first_line_scopes[] = {0, 1};
  const MsScopeEntry first_scopes[] = {{.name_offset = 12, .file_offset = UINT32_MAX, .parent = 0, .call_line = 22}};
  const MsFuncEntry second_funcs[] = {
      {.address = 0x1000, .size = 0x100, .name_offset = 6, .file_offset = 1, .line = 10}};
  const MsLineEntry second_lines[] = {{.pc = 0x1000, .line = 11, .file_offset = UINT32_MAX}};
  const uint32_t second_line_scopes[] = {0};
  const MsTables first = {.abi_version = 3,
                          .funcs = first_funcs,
                          .func_count = 1,
                          .lines = first_lines,
                          .line_count = 2,
                          .strings = first_strings,
                          .strings_len = sizeof first_strings,
                          .line_scopes = first_line_scopes,
                          .scopes = first_scopes,
                          .scope_count = 1};
  const MsTables second = {.abi_version = 3,
                           .funcs = second_funcs,
                           .func_count = 1,
                           .lines = second_lines,
                           .line_count = 1,
                           .strings = second_strings,
                           .strings_len = sizeof second_strings,
                           .line_scopes = second_line_scopes};
  /* the layout of an MsTableSet of two parts, which the compiler writes as data */
  const struct {
    uint32_t abi_version;
    uint32_t count;
    const MsTables *parts[2];
  } both = {MS_TABLES_SET, 2, {&first, &second}};
  ms_frames_install((const MsTables *)&both);
  const MsTables *installed = ms_frames_tables();
  CHECK(ms_frames_find_function(installed, 0x2050) != NULL);
  CHECK(ms_frames_find_function(installed, 0x1010) != NULL);
  ms_frames_release();
}

static void test_record(void) {
  const MsFaultRecord record = {.pid = 7, .kind = MS_FAULT_KIND_DEADLOCK, .message = ms_span_of_text("boom")};
  uint8_t out[128];
  const size_t needed = ms_fault_record_encode(&record, NULL, 0);
  CHECK(needed == 4 + 1 + 4 + 1 + 1 + 4 + 4 + 4 + 4 + 4);
  CHECK(ms_fault_record_encode(&record, out, sizeof out) == needed);
  CHECK(out[0] == 'M' && out[4] == 2 && out[5] == 7 && out[9] == MS_FAULT_KIND_DEADLOCK);
}

static int released[4];
static int released_count = 0;

static void release_first(void) { released[released_count++] = 1; }
static void release_second(void) { released[released_count++] = 2; }

static void test_release(void) {
  ms_release_at_exit(release_first);
  ms_release_at_exit(release_second);
  ms_release_at_exit(release_first); /* already registered: not added again */
  ms_release_run();
  CHECK(released_count == 2 && released[0] == 2 && released[1] == 1); /* the newest first */
  ms_release_run();
  CHECK(released_count == 2); /* each runs once */
}

/* An owner pushes entries and removes each without the lock while a thief takes the oldest: every entry goes to
 * exactly one of them. */
enum { RACE_ENTRIES = 200000, RACE_ISOLATE = 2 };
static atomic_bool race_done;
static _Atomic uint64_t race_stolen;
static _Atomic uint64_t race_stolen_sum;

static void race_thief(void *unused) {
  (void)unused;
  uint64_t id = 0;
  void *work = NULL;
  while (!atomic_load(&race_done) || ms_queue_length(RACE_ISOLATE) != 0) {
    if (ms_queue_steal(RACE_ISOLATE, 0, -1, &id, &work, NULL)) {
      atomic_fetch_add(&race_stolen, 1);
      atomic_fetch_add(&race_stolen_sum, id);
      CHECK(work == &race_done);
    }
  }
}

static void test_queue_race(void) {
  MsSysThread *const thief = ms_sys_thread_spawn(0, race_thief, NULL);
  CHECK(thief != NULL);
  if (thief == NULL) return;
  uint64_t removed = 0;
  uint64_t removed_sum = 0;
  uint64_t sequence[4] = {0};
  for (uint64_t id = 1; id <= RACE_ENTRIES; id++) {
    CHECK(ms_queue_push(RACE_ISOLATE, id, &race_done, false, &sequence[id % 4]));
    if (id % 4 == 0) { /* newest first, as a waiter that runs its own work removes them */
      for (uint64_t back = 0; back < 4; back++) {
        if (ms_queue_remove(RACE_ISOLATE, id - back, sequence[(id - back) % 4])) {
          removed++;
          removed_sum += id - back;
        }
      }
    }
  }
  atomic_store(&race_done, true);
  ms_sys_thread_join(thief);
  const uint64_t total = (uint64_t)RACE_ENTRIES * (RACE_ENTRIES + 1) / 2;
  CHECK(removed + atomic_load(&race_stolen) == RACE_ENTRIES);
  CHECK(removed_sum + atomic_load(&race_stolen_sum) == total);
  ms_queue_release(RACE_ISOLATE, NULL);
}

/* ms_isolate_unregister must wait for any in-flight wake callback before returning. */
static atomic_bool unreg_wake_entered;
static atomic_bool unreg_wake_release;
static atomic_bool unreg_wake_exited;
static atomic_bool unreg_done;
static atomic_uint unreg_slot;

static void blocking_wake(void *argument) {
  (void)argument;
  atomic_store(&unreg_wake_entered, true);
  while (!atomic_load(&unreg_wake_release)) ms_sys_yield();
  atomic_store(&unreg_wake_exited, true);
}

static void unreg_owner(void *unused) {
  (void)unused;
  const uint32_t idx = ms_isolate_register(blocking_wake, NULL);
  CHECK(idx != MS_NO_ISOLATE);
  CHECK(ms_isolate_idle_enter());
  atomic_store(&unreg_slot, idx + 1);
  while (!atomic_load(&unreg_wake_entered)) ms_sys_yield();
  ms_isolate_unregister(idx, NULL);
  CHECK(atomic_load(&unreg_wake_exited));
  atomic_store(&unreg_done, true);
}

static void unreg_poster(void *unused) {
  (void)unused;
  while (atomic_load(&unreg_slot) == 0) ms_sys_yield();
  const uint32_t idx = atomic_load(&unreg_slot) - 1;
  MsMail *const mail = ms_mail_alloc();
  mail->kind = MS_MAIL_TOKEN;
  if (!ms_isolate_post(idx, mail)) ms_mail_free(mail);
}

static void test_isolate_unregister_waits_for_wake(void) {
  MsSysThread *const owner = ms_sys_thread_spawn(0, unreg_owner, NULL);
  MsSysThread *const poster = ms_sys_thread_spawn(0, unreg_poster, NULL);
  CHECK(owner != NULL && poster != NULL);
  while (!atomic_load(&unreg_wake_entered)) ms_sys_yield();
  for (int i = 0; i < 64; i++) ms_sys_yield();
  CHECK(!atomic_load(&unreg_done));
  atomic_store(&unreg_wake_release, true);
  ms_sys_thread_join(poster);
  ms_sys_thread_join(owner);
  CHECK(atomic_load(&unreg_done));
}

static void test_stack_low_underflow(void) {
  MsTask *const task = ms_task_running();
  const uintptr_t saved = task->unwind.hdr.limit;
  /* A limit above the current frame address must report low stack instead of underflowing unsigned subtraction. */
  task->unwind.hdr.limit = (uintptr_t)__builtin_frame_address(0) + 4096;
  CHECK(ms_stack_low());
  task->unwind.hdr.limit = saved;
}

static void guard_post_fault(void *unused) {
  (void)unused;
  ms_fault_post_text(MS_FAULT_KIND_FAULT, "inner fault");
}

static void guard_noop(void *unused) { (void)unused; }

static void test_fault_inside_shield_and_nested_guard(void) {
  MsTask *const task = ms_task_running();
  ms_shield_enter();
  /* Even if a racing stop raised hdr.cancel while entering the shield, ms_cancel_flag() must read 0. */
  atomic_store_explicit(&task->unwind.hdr.cancel, 1, memory_order_relaxed);
  CHECK(ms_cancel_flag() == 0);
  atomic_store_explicit(&task->unwind.hdr.cancel, 0, memory_order_relaxed);

  /* Cancellation inside a shield is deferred until shield exit, whereas faults unwind immediately. */
  ms_cancel_deliver();
  CHECK(!ms_unwinding());
  CHECK(task->unwind.held_unwinding);
  task->unwind.held_unwinding = false;

  ms_fault_post_text(MS_FAULT_KIND_FAULT, "in-shield fault");
  CHECK(ms_unwinding());
  /* Nested shield entered while unwinding at depth 1 pauses unwinding for depth 2 and restores it on exit. */
  ms_shield_enter();
  CHECK(!ms_unwinding());
  ms_shield_exit();
  CHECK(ms_unwinding());
  CHECK(ms_unwinding_take());
  ms_fault_text_release(&task->unwind.pending);

  /* Faults posted inside a shield must still set unwinding and be caught by ms_guard_call. */
  MsFaultText msg = {0};
  const MsGuardStatus st = ms_guard_call(guard_post_fault, NULL, &msg);
  CHECK(st == MS_GUARD_FAULT);
  CHECK(msg.detail != NULL);
  ms_fault_text_release(&msg);

  /* Nested ms_guard_call must preserve outer pending fault and held_unwinding across both ok and faulted inner calls. */
  task->unwind.held_unwinding = true;
  MsFaultText outer_msg = {0};
  CHECK(ms_guard_call(guard_post_fault, NULL, &outer_msg) == MS_GUARD_FAULT);
  task->unwind.pending = outer_msg;
  CHECK(ms_guard_call(guard_noop, NULL, NULL) == MS_GUARD_OK);
  CHECK(task->unwind.pending.detail == outer_msg.detail && task->unwind.held_unwinding);
  MsFaultText inner_msg = {0};
  CHECK(ms_guard_call(guard_post_fault, NULL, &inner_msg) == MS_GUARD_FAULT);
  CHECK(inner_msg.detail != NULL && inner_msg.detail != outer_msg.detail);
  ms_fault_text_release(&inner_msg);
  CHECK(task->unwind.pending.detail == outer_msg.detail && task->unwind.held_unwinding);
  ms_fault_text_release(&task->unwind.pending);
  task->unwind.held_unwinding = false;
  ms_shield_exit();
}

static int dummy_closure_drops = 0;
static void dummy_closure_drop(MsObj *obj) {
  (void)obj;
  dummy_closure_drops++;
}

static void test_promise_end_cancels_deferred(void) {
  MsObj obj = {.drop = dummy_closure_drop};
  dummy_closure_drops = 0;
  const MsPromise id = ms_promise_defer(&obj);
  CHECK(id != 0);
  CHECK(!ms_promise_done(id));
  CHECK(!ms_promise_end(id));
  CHECK(dummy_closure_drops == 1);
  CHECK(ms_promise_done(id));
  CHECK(ms_promise_wait(id, 0) == MS_PROMISE_CANCELLED);
  ms_promise_drop(id);
}

extern int64_t msrt_group_new(void);
extern void msrt_group_free(int64_t group_id);
extern MsPromise msrt_promise_sleep(int64_t ns);
extern void msrt_promise_limit(int64_t id, int64_t ns);
extern void msrt_promise_on_cancel(int64_t id, int64_t cancel_id);
extern int64_t msrt_cancel_new(void);
extern void msrt_cancel_fire(int64_t id);
extern void msrt_cancel_free(int64_t id);

static void spin_sleep_ns(int64_t ns) {
  const int64_t until = ms_sys_monotonic_ns() + ns;
  while (ms_sys_monotonic_ns() < until) ms_sys_yield();
}

static void run_main_noop(void *unused) { (void)unused; }

typedef struct ShieldedSleepClosure {
  MsObj header;
  void (*code)(struct ShieldedSleepClosure *, int64_t);
} ShieldedSleepClosure;

static void shielded_sleep_drop(MsObj *obj) { (void)obj; }

static void shielded_sleep_code(ShieldedSleepClosure *self, int64_t id) {
  (void)self;
  ms_shield_enter();
  (void)ms_task_sleep(30000000);
  ms_shield_exit();
  int64_t v = 1;
  static const MsTypeDesc int_desc = {.size = sizeof(int64_t), .align = _Alignof(int64_t), .kind = MS_KIND_INT};
  ms_promise_put(id, (uint8_t *)&v, &int_desc, false);
}

static void test_group_and_wait_any_timeout_beats_later_timers(void) {
  /* Reproduce a late scheduler wakeup where task->read_limit expires first and later timer promises
   * also become due in the same ms_park_expire() pass. ms_group_next, ms_promise_wait_any, and
   * ms_promise_wait must all report timeout rather than returning a member completed after the deadline. */
  const int64_t saved = ms_task_read_limit(1);
  const MsPromise p0 = msrt_promise_sleep(1000000);
  const MsPromise p1 = msrt_promise_sleep(2000000);
  const int64_t group = msrt_group_new();
  const MsPromise ids[2] = {p0, p1};
  CHECK(ms_group_join(group, ids, 2, 0) == MS_GROUP_JOINED_ALL);
  spin_sleep_ns(5000000);
  CHECK(ms_group_next(group) == -2);
  msrt_group_free(group);
  ms_task_read_limit_restore(saved);
  ms_promise_drop(p0);
  ms_promise_drop(p1);

  const int64_t saved2 = ms_task_read_limit(1);
  const MsPromise q0 = msrt_promise_sleep(1000000);
  const MsPromise q1 = msrt_promise_sleep(2000000);
  const MsPromise qids[2] = {q0, q1};
  spin_sleep_ns(5000000);
  CHECK(ms_promise_wait_any(qids, 2, -1) == -1);
  ms_task_read_limit_restore(saved2);
  ms_promise_drop(q0);
  ms_promise_drop(q1);

  const int64_t saved3 = ms_task_read_limit(1);
  const MsPromise r0 = msrt_promise_sleep(1000000);
  spin_sleep_ns(5000000);
  CHECK(ms_promise_wait(r0, -1) == MS_PROMISE_TIMEOUT);
  ms_task_read_limit_restore(saved3);
  ms_promise_drop(r0);
}

static void test_shielded_read_limit_and_wait_spin(void) {
  /* ms_task_read_limit_passed() must ignore expired read_limit while shielded. */
  const int64_t saved = ms_task_read_limit(1);
  spin_sleep_ns(1000000);
  CHECK(ms_task_read_limit_passed());
  ms_shield_enter();
  CHECK(!ms_task_read_limit_passed());
  ms_shield_exit();
  CHECK(ms_task_read_limit_passed());
  ms_task_read_limit_restore(saved);

  /* ms_promise_wait must exit with MS_PROMISE_TIMEOUT (not busy-spin) when both cell->limit and
   * task->read_limit expire while a shielded runner is still pending. */
  ShieldedSleepClosure cls = {.header = {.drop = shielded_sleep_drop}, .code = shielded_sleep_code};
  const MsPromise p = ms_promise_start_here(&cls.header, NULL);
  msrt_promise_limit(p, 1);
  const int64_t saved_rl = ms_task_read_limit(1000000);
  const int64_t started = ms_sys_monotonic_ns();
  CHECK(ms_promise_wait(p, -1) == MS_PROMISE_TIMEOUT);
  CHECK(ms_sys_monotonic_ns() - started < 25000000);
  ms_task_read_limit_restore(saved_rl);
  ms_promise_drop(p);

  /* ms_task_run_main must restore sched->main_task after joining the root task. */
  MsSched *const sched = ms_sched();
  MsTask *const before = sched->main_task;
  uint8_t outcome = 0;
  MsFaultText msg = {0};
  CHECK(ms_task_run_main(run_main_noop, NULL, 0, &outcome, &msg) == MS_TASK_OK);
  ms_fault_text_free(&msg);
  CHECK(sched->main_task == before);

  /* Switching cancel-switch registrations on a promise must not corrupt or self-loop lists. */
  const int64_t s1 = msrt_cancel_new();
  const int64_t s2 = msrt_cancel_new();
  const MsPromise cp = msrt_promise_sleep(50000000);
  msrt_promise_on_cancel(cp, s1);
  msrt_promise_on_cancel(cp, s1);
  msrt_promise_on_cancel(cp, s2);
  msrt_cancel_fire(s1);
  CHECK(!ms_promise_done(cp));
  msrt_cancel_fire(s2);
  CHECK(ms_promise_wait(cp, 0) == MS_PROMISE_CANCELLED);
  ms_promise_drop(cp);
  msrt_cancel_free(s1);
  msrt_cancel_free(s2);
}

static void test_deadline_and_stop_remote(void) {
  const int64_t sat = ms_sched_deadline_after(INT64_MAX);
  CHECK(sat == INT64_MAX);
  ms_sched_set_stop_target();
  ms_sched_stop_remote(2);
  ms_sched_clear_stop_target();
  ms_sched_teardown();
}

static int map_live_items = 0;
static int64_t map_fail_copy_id = -1;

static int64_t map_fail_drop_id = -1;

static void map_item_drop(uint8_t *slot) {
  int64_t id = 0;
  __builtin_memcpy(&id, slot, sizeof id);
  if (id > 0) map_live_items--;
  if (id == map_fail_drop_id) ms_fault_post_text(MS_FAULT_KIND_FAULT, "drop boom");
}

static void map_item_copy(const uint8_t *src, uint8_t *dst) {
  int64_t id = 0;
  __builtin_memcpy(&id, src, sizeof id);
  if (id == map_fail_copy_id) {
    int64_t zero = 0;
    __builtin_memcpy(dst, &zero, sizeof zero);
    ms_fault_post_text(MS_FAULT_KIND_FAULT, "clone boom");
    return;
  }
  __builtin_memcpy(dst, &id, sizeof id);
  if (id > 0) map_live_items++;
}

static uint8_t map_item_eq(const uint8_t *a, const uint8_t *b) {
  int64_t ia = 0, ib = 0;
  __builtin_memcpy(&ia, a, sizeof ia);
  __builtin_memcpy(&ib, b, sizeof ib);
  return ia == ib ? 1 : 0;
}

static int64_t map_item_hash(const uint8_t *slot) {
  int64_t id = 0;
  __builtin_memcpy(&id, slot, sizeof id);
  return (int64_t)ms_hash_int((uint64_t)id);
}

static const MsTypeDesc map_item_desc = {
    .size = sizeof(int64_t),
    .align = _Alignof(int64_t),
    .kind = MS_KIND_CUSTOM,
    .drop = map_item_drop,
    .copy = map_item_copy,
    .eq = map_item_eq,
    .hash = map_item_hash,
};

static int map_step_calls = 0;
static void map_update_step(uint8_t *env, uint8_t *val) {
  (void)env;
  (void)val;
  map_step_calls++;
}

typedef struct {
  MsMap *dst;
  const MsMap *src;
  int64_t key;
  int64_t init;
  uint8_t got;
  MsList out;
} MapUnwindCtx;

static void call_map_update(void *arg) {
  MapUnwindCtx *c = arg;
  msrt_map_update(c->dst, &map_item_desc, &map_item_desc, (const uint8_t *)&c->key, (uint8_t *)&c->init,
                  map_update_step, NULL);
}

static void call_map_merge(void *arg) {
  MapUnwindCtx *c = arg;
  msrt_map_merge(c->dst, &map_item_desc, &map_item_desc, c->src);
}

static void call_map_get(void *arg) {
  MapUnwindCtx *c = arg;
  int64_t out = 0;
  c->got = msrt_map_get(c->dst, &map_item_desc, &map_item_desc, (const uint8_t *)&c->key, (uint8_t *)&out);
}

static void call_set_add_copy(void *arg) {
  MapUnwindCtx *c = arg;
  msrt_set_add_copy(c->dst, &map_item_desc, (const uint8_t *)&c->key);
}

static void call_set_values(void *arg) {
  MapUnwindCtx *c = arg;
  msrt_set_values(c->dst, &map_item_desc, &c->out);
}

static void test_map_set_clone_unwind(void) {
  map_live_items = 0;
  map_step_calls = 0;

  /* msrt_map_update: panicking key copy must drop initial and not publish or call step. */
  MsMap m = {0};
  map_fail_copy_id = 10;
  map_live_items++; /* initial value owned by call */
  MapUnwindCtx u = {.dst = &m, .key = 10, .init = 20};
  MsFaultText msg = {0};
  CHECK(ms_guard_call(call_map_update, &u, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(m.len == 0 && map_step_calls == 0 && map_live_items == 0);

  /* msrt_map_update: existing key with panicking initial drop must not invoke step. */
  map_fail_copy_id = -1;
  int64_t ek = 7, ev = 70;
  map_live_items += 2;
  ms_map_insert(&m, &map_item_desc, &map_item_desc, (uint8_t *)&ek, (uint8_t *)&ev);
  map_fail_drop_id = 99;
  map_live_items++;
  MapUnwindCtx u2 = {.dst = &m, .key = 7, .init = 99};
  CHECK(ms_guard_call(call_map_update, &u2, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(m.len == 1 && map_step_calls == 0 && map_live_items == 2);
  map_fail_drop_id = -1;
  ms_map_drop(&m, &map_item_desc, &map_item_desc);
  m = (MsMap){0};
  CHECK(map_live_items == 0);

  /* msrt_map_merge: value copy unwind on 2nd entry must drop 2nd entry's already-copied key. */
  MsMap src = {0};
  int64_t k1 = 1, v1 = 101, k2 = 2, v2 = 102;
  map_live_items += 4;
  ms_map_insert(&src, &map_item_desc, &map_item_desc, (uint8_t *)&k1, (uint8_t *)&v1);
  ms_map_insert(&src, &map_item_desc, &map_item_desc, (uint8_t *)&k2, (uint8_t *)&v2);
  map_fail_copy_id = 102;
  MapUnwindCtx mg = {.dst = &m, .src = &src};
  CHECK(ms_guard_call(call_map_merge, &mg, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(m.len == 1 && map_live_items == 6);

  /* msrt_map_get: panicking value copy must return 0. */
  map_fail_copy_id = 101;
  MapUnwindCtx g = {.dst = &m, .key = 1, .got = 1};
  CHECK(ms_guard_call(call_map_get, &g, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(g.got == 0 && map_live_items == 6);

  map_fail_copy_id = -1;
  ms_map_drop(&m, &map_item_desc, &map_item_desc);
  ms_map_drop(&src, &map_item_desc, &map_item_desc);
  CHECK(map_live_items == 0);

  /* msrt_set_add_copy + msrt_set_values unwind cleanup. */
  MsMap s = {0};
  map_fail_copy_id = 50;
  MapUnwindCtx sa = {.dst = &s, .key = 50};
  CHECK(ms_guard_call(call_set_add_copy, &sa, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(s.len == 0 && map_live_items == 0);

  int64_t sk1 = 1, sk2 = 2;
  map_live_items += 2;
  ms_map_insert(&s, &map_item_desc, NULL, (uint8_t *)&sk1, NULL);
  ms_map_insert(&s, &map_item_desc, NULL, (uint8_t *)&sk2, NULL);
  map_fail_copy_id = 2;
  MapUnwindCtx sv = {.dst = &s};
  CHECK(ms_guard_call(call_set_values, &sv, &msg) == MS_GUARD_FAULT);
  ms_fault_text_release(&msg);
  CHECK(sv.out.len == 0 && sv.out.ptr == NULL && map_live_items == 2);

  map_fail_copy_id = -1;
  ms_map_drop(&s, &map_item_desc, NULL);
  CHECK(map_live_items == 0);
}

int main(void) {
  test_timers();
  test_queue();
  test_queue_due();
  test_queue_race();
  test_wake_skips_looker();
  test_isolate_unregister_waits_for_wake();
  test_stack_low_underflow();
  test_fault_inside_shield_and_nested_guard();
  test_promise_end_cancels_deferred();
  test_group_and_wait_any_timeout_beats_later_timers();
  test_shielded_read_limit_and_wait_spin();
  test_deadline_and_stop_remote();
  test_map_set_clone_unwind();
  test_frames();
  test_frames_set();
  test_record();
  test_release();
  return failures == 0 ? 0 : 1;
}

/* isolate.c: scheduler isolate registry, lock-free mail, stall watcher, and worker pool. */
#include "runtime/core/isolate.h"

#include <stdalign.h>
#include <stdatomic.h>

#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/core/scheduler.h"
#include "runtime/sys/spin.h"
#include "runtime/sys/sys.h"

/* ---- isolate registry & mail ---- */

enum { ISO_SLOT_FREE = 0, ISO_SLOT_STARTING = 1, ISO_SLOT_LIVE = 2 };

typedef struct IsoSlot {
  alignas(MS_CACHE_LINE) _Atomic uint32_t state;
  _Atomic uint32_t load;
  _Atomic uint32_t nudged;
  _Atomic uint32_t wake_refs;
  _Atomic(MsMail *) mail;
  MsWakeFn wake;
  void *wake_argument;
} IsoSlot;

static IsoSlot iso_slots[MS_MAX_ISOLATES];
static _Atomic uint32_t iso_live_count;
static _Atomic uint32_t iso_max_isolate;
static _Atomic uint32_t iso_looking_count;
static _Atomic uint64_t iso_looking;
static _Atomic uint64_t iso_asleep;
_Static_assert(MS_MAX_ISOLATES <= 64, "one asleep bit per isolate");
static _Atomic(const MsMailKindOps *) iso_kind_ops[MS_MAIL_KIND_COUNT];
static _Thread_local uint32_t iso_self_index = MS_NO_ISOLATE;
/* A slot's mail list while no thread holds the slot: a post sees it and fails instead of stranding its mail. */
#define ISO_MAIL_CLOSED ((MsMail *)(uintptr_t)1)

enum { MAIL_CACHE_MAX = 64 };
static _Thread_local MsMail *iso_mail_cache;
static _Thread_local uint32_t iso_mail_cache_len;

MsMail *ms_mail_alloc(void) {
  if (iso_mail_cache != NULL) {
    MsMail *const mail = iso_mail_cache;
    iso_mail_cache = mail->next;
    iso_mail_cache_len--;
    *mail = (MsMail){0};
    return mail;
  }
  return ms_alloc_zeroed(sizeof(MsMail));
}

void ms_mail_free(MsMail *mail) {
  if (mail == NULL) return;
  if (iso_self_index != MS_NO_ISOLATE && iso_mail_cache_len < MAIL_CACHE_MAX) {
    mail->next = iso_mail_cache;
    iso_mail_cache = mail;
    iso_mail_cache_len++;
    return;
  }
  ms_free(mail);
}

static void mail_cache_drain(void) {
  MsMail *mail = iso_mail_cache;
  iso_mail_cache = NULL;
  iso_mail_cache_len = 0;
  while (mail != NULL) {
    MsMail *const next = mail->next;
    ms_free(mail);
    mail = next;
  }
}

void ms_isolate_set_mail_kind(uint32_t kind, const MsMailKindOps *ops) {
  if (kind < MS_MAIL_KIND_COUNT) atomic_store(&iso_kind_ops[kind], ops);
}

const MsMailKindOps *ms_isolate_mail_kind(uint32_t kind) {
  return kind < MS_MAIL_KIND_COUNT ? atomic_load(&iso_kind_ops[kind]) : NULL;
}

uint32_t ms_isolate_register(MsWakeFn wake, void *argument) {
  for (uint32_t i = 0; i < MS_MAX_ISOLATES; i++) {
    uint32_t expected = ISO_SLOT_FREE;
    if (!atomic_compare_exchange_strong(&iso_slots[i].state, &expected, ISO_SLOT_STARTING)) continue;
    iso_slots[i].wake = wake;
    iso_slots[i].wake_argument = argument;
    atomic_fetch_and(&iso_asleep, ~(UINT64_C(1) << i));
    atomic_fetch_and(&iso_looking, ~(UINT64_C(1) << i));
    atomic_store(&iso_slots[i].load, 0);
    atomic_store(&iso_slots[i].nudged, 0);
    atomic_store(&iso_slots[i].wake_refs, 0);
    atomic_store(&iso_slots[i].mail, NULL); /* opens the list a stopped holder closed */
    /* Publish bound before ISO_SLOT_LIVE so readers iterating up to ms_isolate_bound() see every live slot. */
    uint32_t bound = atomic_load_explicit(&iso_max_isolate, memory_order_relaxed);
    while (bound < i + 1 && !atomic_compare_exchange_weak_explicit(&iso_max_isolate, &bound, i + 1,
                                                                   memory_order_release, memory_order_relaxed)) {
    }
    atomic_store_explicit(&iso_slots[i].state, ISO_SLOT_LIVE, memory_order_release);
    atomic_fetch_add(&iso_live_count, 1);
    iso_self_index = i;
    return i;
  }
  return MS_NO_ISOLATE;
}

static void iso_wake_slot(IsoSlot *slot) {
  atomic_fetch_add_explicit(&slot->wake_refs, 1, memory_order_acq_rel);
  atomic_thread_fence(memory_order_seq_cst);
  if (atomic_load_explicit(&slot->state, memory_order_acquire) == ISO_SLOT_LIVE && slot->wake != NULL)
    slot->wake(slot->wake_argument);
  atomic_fetch_sub_explicit(&slot->wake_refs, 1, memory_order_release);
}

void ms_isolate_unregister(uint32_t index, void (*discard)(MsMail *mail)) {
  if (index >= MS_MAX_ISOLATES) return;
  IsoSlot *const slot = &iso_slots[index];
  atomic_store_explicit(&slot->state, ISO_SLOT_STARTING, memory_order_seq_cst);
  atomic_fetch_and(&iso_asleep, ~(UINT64_C(1) << index));
  MsMail *mail = atomic_exchange(&slot->mail, ISO_MAIL_CLOSED);
  if (mail == ISO_MAIL_CLOSED) mail = NULL;
  while (mail != NULL) {
    MsMail *const next = mail->next;
    const MsMailKindOps *const ops = ms_isolate_mail_kind(mail->kind);
    if (ops != NULL && ops->discard != NULL)
      ops->discard(mail);
    else if (discard != NULL)
      discard(mail);
    ms_free(mail);
    mail = next;
  }
  unsigned spins = 0;
  while (atomic_load_explicit(&slot->wake_refs, memory_order_seq_cst) != 0)
    if (++spins >= MS_SPIN_BUSY_LOOPS) ms_sys_yield();
  slot->wake = NULL;
  slot->wake_argument = NULL;
  atomic_fetch_sub(&iso_live_count, 1);
  if (iso_self_index == index) {
    iso_self_index = MS_NO_ISOLATE;
    mail_cache_drain();
  }
  atomic_store_explicit(&slot->state, ISO_SLOT_FREE, memory_order_release);
}

uint32_t ms_isolate_self(void) { return iso_self_index; }

bool ms_isolate_live(uint32_t index) {
  return index < MS_MAX_ISOLATES &&
         atomic_load_explicit(&iso_slots[index].state, memory_order_acquire) == ISO_SLOT_LIVE;
}

uint32_t ms_isolate_bound(void) {
  const uint32_t bound = atomic_load_explicit(&iso_max_isolate, memory_order_acquire);
  return bound <= MS_MAX_ISOLATES ? bound : MS_MAX_ISOLATES;
}

uint32_t ms_isolate_count(void) { return atomic_load(&iso_live_count); }

uint32_t ms_isolate_load(uint32_t index) { return index < MS_MAX_ISOLATES ? atomic_load(&iso_slots[index].load) : 0; }

void ms_isolate_set_load(uint32_t load) {
  if (iso_self_index < MS_MAX_ISOLATES)
    atomic_store_explicit(&iso_slots[iso_self_index].load, load, memory_order_relaxed);
}

bool ms_isolate_post(uint32_t target, MsMail *mail) {
  if (!ms_isolate_live(target)) return false;
  IsoSlot *const slot = &iso_slots[target];
  mail->from = iso_self_index;
  MsMail *head = atomic_load_explicit(&slot->mail, memory_order_relaxed);
  do {
    if (head == ISO_MAIL_CLOSED) {
      atomic_thread_fence(memory_order_acquire);
      return false;
    }
    mail->next = head;
  } while (
      !atomic_compare_exchange_weak_explicit(&slot->mail, &head, mail, memory_order_release, memory_order_relaxed));
  /* Pair with iso_asleep so either sender wakes sleeper or sleeper observes mail. */
  atomic_thread_fence(memory_order_seq_cst);
  if ((atomic_load(&iso_asleep) >> target & 1) != 0) iso_wake_slot(slot);
  return true;
}

bool ms_isolate_send(uint32_t target, MsMail msg) {
  if (!ms_isolate_live(target)) return false;
  MsMail *const mail = ms_mail_alloc();
  *mail = msg;
  if (ms_isolate_post(target, mail)) return true;
  ms_mail_free(mail);
  return false;
}

MsMail *ms_isolate_take(void) {
  if (iso_self_index >= MS_MAX_ISOLATES) return NULL;
  MsMail *newest = atomic_exchange_explicit(&iso_slots[iso_self_index].mail, NULL, memory_order_acquire);
  MsMail *oldest_first = NULL;
  while (newest != NULL) {
    MsMail *const next = newest->next;
    newest->next = oldest_first;
    oldest_first = newest;
    newest = next;
  }
  return oldest_first;
}

bool ms_isolate_has_mail(void) {
  return iso_self_index < MS_MAX_ISOLATES &&
         atomic_load_explicit(&iso_slots[iso_self_index].mail, memory_order_relaxed) != NULL;
}

bool ms_isolate_idle_enter(void) {
  if (iso_self_index >= MS_MAX_ISOLATES) return true;
  atomic_fetch_or(&iso_asleep, UINT64_C(1) << iso_self_index);
  atomic_thread_fence(memory_order_seq_cst);
  if (atomic_load(&iso_slots[iso_self_index].mail) != NULL) {
    atomic_fetch_and(&iso_asleep, ~(UINT64_C(1) << iso_self_index));
    return false;
  }
  return true;
}

void ms_isolate_idle_leave(void) {
  if (iso_self_index < MS_MAX_ISOLATES) {
    atomic_fetch_and(&iso_asleep, ~(UINT64_C(1) << iso_self_index));
    ms_watch_stir();
  }
}

uint64_t ms_isolate_resting(uint64_t *live) {
  *live = 0;
  const uint32_t bound = ms_isolate_bound();
  for (uint32_t i = 0; i < bound; i++)
    if (atomic_load(&iso_slots[i].state) == ISO_SLOT_LIVE) *live |= UINT64_C(1) << i;
  return atomic_load(&iso_asleep) & *live;
}

void ms_token_post_remote(uint64_t token) {
  (void)ms_isolate_send((uint32_t)(token >> MS_TOKEN_ISOLATE_SHIFT), (MsMail){.kind = MS_MAIL_TOKEN, .a = token});
}

static bool iso_wake_lowest(uint64_t candidates) {
  for (uint64_t left = candidates; left != 0; left &= left - 1) {
    const uint32_t i = (uint32_t)__builtin_ctzll(left);
    IsoSlot *const slot = &iso_slots[i];
    if (atomic_load_explicit(&slot->state, memory_order_acquire) != ISO_SLOT_LIVE) continue;
    const uint64_t bit = UINT64_C(1) << i;
    if ((atomic_fetch_and(&iso_asleep, ~bit) & bit) != 0) {
      atomic_store(&slot->nudged, 1);
      iso_wake_slot(slot);
      return true;
    }
  }
  return false;
}

bool ms_isolate_wake_one(uint32_t except) {
  const uint64_t self = except < MS_MAX_ISOLATES ? UINT64_C(1) << except : 0;
  const uint64_t sleeping = atomic_load(&iso_asleep) & ~self;
  return iso_wake_lowest(sleeping & ~atomic_load(&iso_looking)) || iso_wake_lowest(sleeping);
}

bool ms_isolate_take_nudge(void) {
  return iso_self_index < MS_MAX_ISOLATES &&
         atomic_load_explicit(&iso_slots[iso_self_index].nudged, memory_order_relaxed) != 0 &&
         atomic_exchange(&iso_slots[iso_self_index].nudged, 0) != 0;
}

void ms_isolate_look_begin(void) {
  if (iso_self_index < MS_MAX_ISOLATES) atomic_fetch_or(&iso_looking, UINT64_C(1) << iso_self_index);
  atomic_fetch_add(&iso_looking_count, 1);
}

void ms_isolate_look_end(void) {
  atomic_fetch_sub(&iso_looking_count, 1);
  if (iso_self_index < MS_MAX_ISOLATES) atomic_fetch_and(&iso_looking, ~(UINT64_C(1) << iso_self_index));
}

bool ms_isolate_any_looking(void) { return atomic_load(&iso_looking_count) != 0; }

/* ---- stall watcher ---- */

enum {
  WTCH_SLOW_TICKS = 20,
  WTCH_OFTEN_FOR_TICKS = 1000,
  WTCH_QUIET_LOOKS = 20,
  WTCH_MAX_HOOKS = 8,
};

typedef struct WtchMarks {
  alignas(MS_CACHE_LINE) _Atomic uint64_t seen;
  _Atomic uint64_t stirred;
} WtchMarks;

static _Atomic uint64_t wtch_epoch;
static _Atomic bool wtch_asleep;
static _Atomic bool wtch_stopping;
static _Atomic uint32_t wtch_starting;
static _Atomic(MsWatchHook) wtch_hooks[WTCH_MAX_HOOKS];
static WtchMarks wtch_marks[MS_MAX_ISOLATES];
static MsSysSignal *wtch_signal;
static MsSysThread *wtch_thread;

uint64_t ms_watch_epoch(void) { return atomic_load_explicit(&wtch_epoch, memory_order_relaxed); }

void ms_watch_turn(void) {
  if (iso_self_index < MS_MAX_ISOLATES)
    atomic_store_explicit(&wtch_marks[iso_self_index].seen, ms_watch_epoch(), memory_order_relaxed);
}

void ms_watch_stir(void) {
  if (iso_self_index >= MS_MAX_ISOLATES) return;
  atomic_store_explicit(&wtch_marks[iso_self_index].stirred, ms_watch_epoch(), memory_order_relaxed);
  if (atomic_load(&wtch_asleep) && atomic_exchange(&wtch_asleep, false)) ms_sys_signal_send(wtch_signal);
}

bool ms_watch_held_up(MsWatchLook look, uint64_t resting, uint32_t isolate) {
  if (isolate >= MS_MAX_ISOLATES || (resting >> isolate & 1) != 0) return false;
  const uint64_t turned = atomic_load_explicit(&wtch_marks[isolate].seen, memory_order_relaxed);
  const uint64_t left = atomic_load_explicit(&wtch_marks[isolate].stirred, memory_order_relaxed);
  return (turned > left ? turned : left) < look.last;
}

static bool wtch_all_rest(uint64_t resting, uint64_t live) { return (resting & live) == live; }

static void wtch_main(void *argument) {
  (void)argument;
  uint32_t quiet = 0;
  uint64_t often_until = 0;
  while (!atomic_load(&wtch_stopping)) {
    if (atomic_load_explicit(&wtch_asleep, memory_order_acquire)) {
      (void)ms_sys_signal_wait(wtch_signal, -1);
      continue;
    }
    const uint64_t last = ms_watch_epoch();
    const uint64_t step = last < often_until ? 1 : WTCH_SLOW_TICKS;
    if (ms_sys_signal_wait(wtch_signal, (int64_t)(step * MS_WATCH_TICK_NS))) continue;
    const MsWatchLook look = {.now = last + step, .last = last};
    atomic_store_explicit(&wtch_epoch, look.now, memory_order_relaxed);
    uint64_t live = 0;
    const uint64_t resting = ms_isolate_resting(&live);
    for (size_t i = 0; i < MS_COUNT_OF(wtch_hooks); i++) {
      const MsWatchHook hook = atomic_load(&wtch_hooks[i]);
      if (hook != NULL && hook(look, resting)) often_until = look.now + WTCH_OFTEN_FOR_TICKS;
    }
    quiet = wtch_all_rest(resting, live) ? quiet + 1 : 0;
    if (quiet >= WTCH_QUIET_LOOKS) {
      quiet = 0;
      atomic_store(&wtch_asleep, true);
      uint64_t live_now = 0;
      const uint64_t resting_now = ms_isolate_resting(&live_now);
      if (!wtch_all_rest(resting_now, live_now)) atomic_store(&wtch_asleep, false);
    }
  }
}

static bool wtch_start(void) {
  uint32_t expected = 0;
  if (!atomic_compare_exchange_strong(&wtch_starting, &expected, 1)) {
    while (atomic_load(&wtch_starting) == 1) ms_sys_yield();
    return atomic_load(&wtch_starting) == 2;
  }
  atomic_store(&wtch_stopping, false);
  atomic_store(&wtch_asleep, false);
  wtch_signal = ms_sys_signal_new();
  if (wtch_signal != NULL) wtch_thread = ms_sys_thread_spawn(0, wtch_main, NULL);
  if (wtch_thread == NULL) {
    if (wtch_signal != NULL) {
      ms_sys_signal_free(wtch_signal);
      wtch_signal = NULL;
    }
    atomic_store(&wtch_starting, 0);
    return false;
  }
  atomic_store(&wtch_starting, 2);
  return true;
}

static bool wtch_place_hook(MsWatchHook hook) {
  for (size_t i = 0; i < MS_COUNT_OF(wtch_hooks); i++) {
    MsWatchHook current = atomic_load(&wtch_hooks[i]);
    if (current == NULL && atomic_compare_exchange_strong(&wtch_hooks[i], &current, hook)) return true;
    if (current == hook) return true;
  }
  return false;
}

bool ms_watch_add_hook(MsWatchHook hook) { return wtch_place_hook(hook) && wtch_start(); }

void ms_watch_stop(void) {
  if (atomic_load(&wtch_starting) != 2) return;
  atomic_store(&wtch_stopping, true);
  ms_sys_signal_send(wtch_signal);
  ms_sys_thread_join(wtch_thread);
  ms_sys_signal_free(wtch_signal);
  wtch_thread = NULL;
  wtch_signal = NULL;
  for (size_t i = 0; i < MS_COUNT_OF(wtch_hooks); i++) atomic_store(&wtch_hooks[i], NULL);
  atomic_store(&wtch_starting, 0);
}

/* ---- worker isolates ---- */

enum { WRK_STACK = 0, WRK_SPREAD_WEIGHT = 1024 };

typedef struct WrkWorker {
  MsSysThread *thread;
  _Atomic uint32_t isolate;
  _Atomic uint32_t failed;
} WrkWorker;

static MsWorkerEnv wrk_config;
static _Atomic uint32_t wrk_limit_cache = 1;
static _Atomic bool wrk_stress_on;
static WrkWorker wrk_list[MS_MAX_ISOLATES];
static _Atomic uint32_t wrk_started;
static _Atomic uint32_t wrk_spawning;
static _Atomic bool wrk_stopping;
static _Atomic uint32_t wrk_assigned[MS_MAX_ISOLATES];

void ms_workers_configure(const MsWorkerEnv *env) {
  wrk_config = *env;
  wrk_config.hooks.service = true;
  atomic_store(&wrk_stress_on, env->stress);
  ms_workers_set_limit(env->limit);
}

bool ms_workers_stress(void) { return atomic_load_explicit(&wrk_stress_on, memory_order_relaxed); }

int64_t ms_workers_own_beat(size_t queued) {
  if (ms_workers_stress()) return MS_WORKER_STRESS_OWN_BEAT_NS;
  return queued > 1 ? MS_WORKER_BEAT_NS : 0;
}

void ms_workers_set_limit(uint32_t limit) {
  uint32_t bounded = limit > MS_MAX_ISOLATES ? MS_MAX_ISOLATES : limit;
  const uint32_t floor = ms_workers_stress() ? 2 : 1;
  if (bounded < floor) bounded = floor;
  atomic_store(&wrk_limit_cache, bounded);
}

uint32_t ms_workers_limit(void) { return atomic_load_explicit(&wrk_limit_cache, memory_order_relaxed); }

static void wrk_root_entry(void *argument) {
  (void)argument;
  const uint64_t token = ms_token_new(0);
  for (;;) {
    ms_stats_park_internal(true);
    const uint32_t result = token != 0 ? ms_token_park(token, -1) : MS_WAIT_FAILED;
    if (result == MS_WAIT_FAILED || result == MS_WAIT_CANCELLED) break;
    ms_stats_park_internal(false);
  }
}

static void wrk_main(void *argument) {
  WrkWorker *const self = argument;
  MsWakeFn wake = NULL;
  void *wake_argument = NULL;
  if (!wrk_config.setup(&wake, &wake_argument)) {
    atomic_store(&self->failed, 1);
    return;
  }
  ms_sched_set_hooks(&wrk_config.hooks);
  const uint32_t index = ms_sched_attach(wake, wake_argument);
  if (index == MS_NO_ISOLATE) {
    atomic_store(&self->failed, 1);
    ms_sched_teardown();
    if (wrk_config.finish != NULL) wrk_config.finish();
    return;
  }
  atomic_store_explicit(&self->isolate, index, memory_order_release);
  uint8_t outcome = 0;
  MsFaultText message = {0};
  (void)ms_task_run_main(wrk_root_entry, NULL, 0, &outcome, &message);
  ms_fault_text_free(&message);
  ms_sched_teardown();
  ms_quiesce_run();
  if (wrk_config.finish != NULL) wrk_config.finish();
}

static uint32_t wrk_wait_reg(WrkWorker *w) {
  uint32_t index = MS_NO_ISOLATE;
  while ((index = atomic_load_explicit(&w->isolate, memory_order_acquire)) == MS_NO_ISOLATE &&
         atomic_load(&w->failed) == 0) {
    ms_sys_yield();
  }
  return index;
}

static WrkWorker *wrk_spawn_next(void) {
  if (atomic_load_explicit(&wrk_stopping, memory_order_acquire)) return NULL;
  const uint32_t count = atomic_load(&wrk_started);
  if (count + 1 >= ms_workers_limit() || count >= MS_MAX_ISOLATES) return NULL;
  WrkWorker *const worker = &wrk_list[count];
  atomic_store(&worker->isolate, MS_NO_ISOLATE);
  atomic_store(&worker->failed, 0);
  worker->thread = ms_sys_thread_spawn(WRK_STACK, wrk_main, worker);
  if (worker->thread != NULL) {
    atomic_fetch_add(&wrk_started, 1);
    return worker;
  }
  return NULL;
}

static void wrk_start_one_blocking(void) {
  if (atomic_load_explicit(&wrk_stopping, memory_order_acquire)) return;
  while (atomic_exchange(&wrk_spawning, 1) != 0) ms_sys_yield();
  WrkWorker *const w = wrk_spawn_next();
  if (w != NULL) (void)wrk_wait_reg(w);
  atomic_store(&wrk_spawning, 0);
}

uint32_t ms_workers_spread_pick(void) {
  if (ms_workers_limit() <= 1 || atomic_load_explicit(&wrk_stopping, memory_order_acquire)) return MS_NO_ISOLATE;
  if (ms_isolate_count() < ms_workers_limit()) wrk_start_one_blocking();
  const uint32_t count = atomic_load(&wrk_started);
  for (uint32_t i = 0; i < count && i < MS_MAX_ISOLATES; i++) (void)wrk_wait_reg(&wrk_list[i]);
  const uint32_t bound = ms_isolate_bound();
  uint32_t best = MS_NO_ISOLATE;
  uint64_t best_score = UINT64_MAX;
  for (uint32_t i = 0; i < bound; i++) {
    if (!ms_isolate_live(i)) continue;
    const uint64_t score = (uint64_t)atomic_load(&wrk_assigned[i]) * WRK_SPREAD_WEIGHT + (uint64_t)ms_isolate_load(i);
    if (score < best_score) {
      best = i;
      best_score = score;
    }
  }
  if (best != MS_NO_ISOLATE) atomic_fetch_add(&wrk_assigned[best], 1);
  return best;
}

void ms_workers_spread_release(uint32_t isolate) {
  if (isolate < MS_MAX_ISOLATES) atomic_fetch_sub(&wrk_assigned[isolate], 1);
}

void ms_workers_nudge(void) {
  if (!ms_isolate_any_looking()) ms_workers_nudge_next();
}

void ms_workers_nudge_next(void) {
  if (ms_workers_limit() <= 1 || atomic_load_explicit(&wrk_stopping, memory_order_acquire) ||
      ms_isolate_wake_one(iso_self_index)) {
    return;
  }
  if (atomic_load(&wrk_started) + 1 >= ms_workers_limit() || atomic_exchange(&wrk_spawning, 1) != 0) return;
  (void)wrk_spawn_next();
  atomic_store(&wrk_spawning, 0);
}

void ms_workers_shutdown(void) {
  while (atomic_exchange(&wrk_spawning, 1) != 0) ms_sys_yield();
  atomic_store_explicit(&wrk_stopping, true, memory_order_release);
  const uint32_t count = atomic_load(&wrk_started);
  atomic_store(&wrk_spawning, 0);
  for (uint32_t i = 0; i < count; i++) {
    const uint32_t index = wrk_wait_reg(&wrk_list[i]);
    if (index != MS_NO_ISOLATE) (void)ms_isolate_send(index, (MsMail){.kind = MS_MAIL_STOP, .a = 15});
  }
  for (uint32_t i = 0; i < count; i++) ms_sys_thread_join(wrk_list[i].thread);
  for (uint32_t i = 0; i < MS_MAX_ISOLATES; i++) atomic_store(&wrk_assigned[i], 0);
  atomic_store(&wrk_started, 0);
  atomic_store_explicit(&wrk_stopping, false, memory_order_release);
}

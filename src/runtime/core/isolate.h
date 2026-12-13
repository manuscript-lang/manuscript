/* isolate.h: scheduler thread (isolate) registry, lock-free mail, worker pool, and stall watcher. */
#ifndef MS_RUNTIME_CORE_ISOLATE_H
#define MS_RUNTIME_CORE_ISOLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/layout.h"
#include "base/safe.h"
#include "runtime/core/fault.h"

/* ---- isolate registry & mail ---- */

typedef enum MsMailKind {
  MS_MAIL_TOKEN = 1, /* a = token id, b = value */
  MS_MAIL_PROMISE, /* promise events */
  MS_MAIL_STOP, /* a = signal */
  MS_MAIL_IDLE, /* idle connections (src/runtime/net): a = op, p = row */
  MS_MAIL_WAKE_FD, /* a = task handle, b = fd */
  MS_MAIL_SHARED, /* p = a shared block whose owner must merge its count (shared.c) */
  MS_MAIL_KIND_COUNT,
} MsMailKind;

typedef struct MsMail {
  struct MsMail *next;
  uint32_t kind;
  uint32_t from; /* sender isolate, or MS_NO_ISOLATE */
  uint64_t a, b, c;
  void *p;
  const void *q;
} MsMail;

typedef void (*MsWakeFn)(void *argument);

typedef struct MsMailKindOps {
  void (*handle)(MsMail *mail);
  void (*discard)(MsMail *mail);
} MsMailKindOps;

void ms_isolate_set_mail_kind(uint32_t kind, const MsMailKindOps *ops);
const MsMailKindOps *ms_isolate_mail_kind(uint32_t kind);

uint32_t ms_isolate_register(MsWakeFn wake, void *argument);
void ms_isolate_unregister(uint32_t index, void (*discard)(MsMail *mail));
uint32_t ms_isolate_self(void);
/* This thread's hold on its isolate slot: unique across every registration (slot in the low 6 bits), 0 when it holds
 * none. It turns 0 before the slot stops taking mail, so work keyed to it never outlives the registration. */
enum { MS_ISOLATE_TOKEN_SHIFT = 6, MS_ISOLATE_TOKEN_MASK = (1u << MS_ISOLATE_TOKEN_SHIFT) - 1 };
uint64_t ms_isolate_token(void);
/* Slot index encoded in the low bits of a non-zero isolate token. */
static inline uint32_t ms_isolate_token_slot(uint64_t token) { return (uint32_t)(token & MS_ISOLATE_TOKEN_MASK); }
bool ms_isolate_live(uint32_t index);
uint32_t ms_isolate_bound(void);
uint32_t ms_isolate_count(void);
uint32_t ms_isolate_load(uint32_t index);
void ms_isolate_set_load(uint32_t load);

MsMail *ms_mail_alloc(void);
void ms_mail_free(MsMail *mail);

MS_NODISCARD bool ms_isolate_post(uint32_t target, MsMail *mail) MS_NONNULL;
/* Like ms_isolate_post, waking `target` only when it has a pending cancel waiting for MAIL_STARTED. */
MS_NODISCARD bool ms_isolate_post_quiet(uint32_t target, MsMail *mail) MS_NONNULL;
void ms_isolate_want_cancel_add(int32_t delta);
MsMail *ms_isolate_take(void);
bool ms_isolate_has_mail(void);
MS_NODISCARD bool ms_isolate_idle_enter(void);
void ms_isolate_idle_leave(void);

uint64_t ms_isolate_resting(uint64_t *live);
bool ms_isolate_wake_one(uint32_t except);
bool ms_isolate_take_nudge(void);
void ms_isolate_look_begin(void);
void ms_isolate_look_end(void);
bool ms_isolate_any_looking(void);
void ms_token_post_remote(uint64_t token);

/* ---- scheduler hooks ---- */

typedef struct MsSchedHooks {
  void (*exit_process)(int status);
  void (*flush_output)(void);
  void (*task_fault)(const MsFaultText *message);
  bool service;
} MsSchedHooks;

/* ---- worker isolates ---- */

#define MS_WORKER_BEAT_NS 20000
#define MS_WORKER_STRESS_OWN_BEAT_NS (500 * MS_WORKER_BEAT_NS)
#define MS_WORKER_LOOK_MAX_NS (10 * MS_WORKER_BEAT_NS)
#define MS_WORKER_EMPTY_LOOKS 20

typedef struct MsWorkerEnv {
  bool stress;
  uint32_t limit;
  MsSchedHooks hooks;
  bool (*setup)(MsWakeFn *wake, void **wake_argument); /* opens the worker thread's reactor */
  void (*finish)(void);
} MsWorkerEnv;

void ms_workers_configure(const MsWorkerEnv *env) MS_NONNULL;
void ms_workers_set_limit(uint32_t limit);
bool ms_workers_stress(void);
int64_t ms_workers_own_beat(size_t queued);
uint32_t ms_workers_limit(void);
uint32_t ms_workers_spread_pick(void);
void ms_workers_spread_release(uint32_t isolate);
void ms_workers_nudge(void);
void ms_workers_nudge_next(void);
void ms_workers_shutdown(void);

/* ---- stall watcher ---- */

#define MS_WATCH_TICK_NS 100000

typedef struct MsWatchLook {
  uint64_t now;
  uint64_t last;
} MsWatchLook;

typedef bool (*MsWatchHook)(MsWatchLook look, uint64_t resting);

uint64_t ms_watch_epoch(void);
bool ms_watch_add_hook(MsWatchHook hook);
void ms_watch_turn(void);
void ms_watch_stir(void);
bool ms_watch_held_up(MsWatchLook look, uint64_t resting, uint32_t isolate);
void ms_watch_stop(void);

#endif

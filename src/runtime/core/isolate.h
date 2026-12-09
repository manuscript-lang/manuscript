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
  MS_MAIL_PROMISE,   /* promise events */
  MS_MAIL_CALL,      /* run `fn(argument)` on target */
  MS_MAIL_STOP,      /* a = signal */
  MS_MAIL_IDLE,      /* idle connections (src/runtime/net): a = op, p = row */
  MS_MAIL_WAKE_FD,   /* a = task handle, b = fd */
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
bool ms_isolate_live(uint32_t index);
uint32_t ms_isolate_bound(void);
uint32_t ms_isolate_count(void);
uint32_t ms_isolate_load(uint32_t index);
void ms_isolate_set_load(uint32_t load);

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
void ms_token_post_remote(uint64_t token, uint64_t value);

/* ---- scheduler hooks & poller interface ---- */

typedef struct MsSchedHooks {
  void (*fault)(MsFaultKind kind, const char *message);
  void (*exit_process)(int status);
  void (*flush_output)(void);
  void (*end_started)(uint64_t base);
  void (*task_fault)(const MsFaultText *message);
  bool (*timer_live)(uint64_t id, int64_t deadline);
  void (*timer_fire)(uint64_t id, int64_t deadline);
  bool (*fd_ready)(uint64_t id, uint32_t bits);
  bool (*park_begin)(uint64_t token);
  bool (*park_end)(void);
  void (*mail)(MsMail *mail);
  void (*teardown)(void);
  void (*discard_mail)(MsMail *mail);
  bool (*idle)(int64_t *wait_ns);
  void (*idle_over)(void);
  bool (*pending)(void);
  void (*start_queued)(void);
  bool service;
} MsSchedHooks;

typedef struct MsPollReady {
  uintptr_t fd;
  uint32_t bits;
} MsPollReady;

enum { MS_POLL_ARMED = 0, MS_POLL_ALWAYS = 1, MS_POLL_FAILED = -1 };

typedef struct MsPollOps {
  int (*watch)(int fd, uint32_t events);
  void (*unwatch)(int fd);
  long (*wait)(int64_t timeout_ns, MsPollReady *out, size_t capacity);
} MsPollOps;

/* ---- worker isolates ---- */

#define MS_WORKER_BEAT_NS 20000
#define MS_WORKER_STRESS_OWN_BEAT_NS (500 * MS_WORKER_BEAT_NS)
#define MS_WORKER_LOOK_MAX_NS (10 * MS_WORKER_BEAT_NS)
#define MS_WORKER_EMPTY_LOOKS 20

typedef struct MsWorkerEnv {
  bool stress;
  uint32_t limit;
  MsSchedHooks hooks;
  bool (*setup)(MsPollOps *poll, MsWakeFn *wake, void **wake_argument);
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

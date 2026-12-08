/* promise.h: promises, wait groups, cancel switches, cross-isolate ops, and promise/group/cancel ABI. */
#ifndef MS_RUNTIME_CORE_PROMISE_H
#define MS_RUNTIME_CORE_PROMISE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/desc.h"
#include "base/list.h"
#include "base/safe.h"
#include "base/string.h"
#include "runtime/core/fault.h"
#include "runtime/core/isolate.h"
#include "runtime/core/task.h"

typedef int64_t MsPromise;

MS_LIST_DEFINE(MsPromiseList, ms_promise_list, MsPromise)

enum {
  MS_PROMISE_OK = 0,
  MS_PROMISE_ERROR = 1,
  MS_PROMISE_TIMEOUT = 2,
  MS_PROMISE_CANCELLED = 3,
  MS_PROMISE_CLOSED = 4,
  MS_PROMISE_FAILED = 5,
};

#define MS_WAITER_CANCELLED INT64_MIN

typedef bool (*MsPromiseRetry)(MsPromise id, uintptr_t state, uint32_t bits);
typedef void (*MsPromiseUnread)(int64_t pipe, void *block, const MsTypeDesc *desc);

void ms_promise_set_unread(MsPromiseUnread unread);
void ms_promise_hooks(MsSchedHooks *hooks) MS_NONNULL;

/* ---- lifecycle & work ---- */

MsPromise ms_promise_new(void);
void ms_promise_put(MsPromise id, uint8_t *value, const MsTypeDesc *desc, bool failed) MS_NONNULL_ARGS(2, 3);
MS_NODISCARD bool ms_promise_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out) MS_NONNULL;
bool ms_promise_done(MsPromise id);
int64_t ms_promise_wait(MsPromise id, int64_t timeout_ns);
int64_t ms_promise_result(MsPromise id, const MsTypeDesc *desc, uint8_t *out, bool *taken);
void ms_promise_on_cancel(MsPromise id, int64_t cancel);
void ms_promise_cancel(MsPromise id);
void ms_promise_limit(MsPromise id, int64_t timeout_ns);
bool ms_promise_end(MsPromise id);
void ms_promise_drop(MsPromise id);
bool ms_promise_close(MsPromise id);
MsFaultText ms_promise_fault_report(MsPromise id);

typedef enum MsPromiseProbe {
  MS_PROMISE_GONE = 0,
  MS_PROMISE_PENDING,
  MS_PROMISE_DONE_PROBE,
  MS_PROMISE_FAILED_PROBE,
} MsPromiseProbe;
MsPromiseProbe ms_promise_probe(MsPromise id);
bool ms_promise_completes_elsewhere(MsPromise id);
bool ms_promise_is_foreign(MsPromise id);
void ms_promise_set_grouped(MsPromise id, bool grouped);
bool ms_promise_run_inline(MsPromise id);
int64_t ms_promise_wait_any(const MsPromise *ids, size_t count, int64_t timeout_ns);

MsPromise ms_promise_start(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_here(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_spread(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_idle(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_defer(MsObj *closure) MS_NONNULL_ARGS(1);

/* ---- I/O promises & foreign watches ---- */

MsPromise ms_promise_sleep(int64_t ns);
void ms_promise_io_done_unit(MsPromise id);
void ms_promise_io_done(MsPromise id);
void ms_promise_io_done_int(MsPromise id, int64_t value);
void ms_promise_io_done_block(MsPromise id, void *block, const MsTypeDesc *desc, int64_t pipe) MS_NONNULL_ARGS(2, 3);
MS_NODISCARD bool ms_promise_io_on_ready(MsPromise id, int fd, uint32_t events, int64_t timeout_ns,
                                         MsPromiseRetry retry, uintptr_t state) MS_NONNULL_ARGS(5);
void ms_promise_on_drop(MsPromise id, MsPromiseRetry cancel, uintptr_t state) MS_NONNULL_ARGS(2);
void ms_promise_set_remote_wake(MsPromise id);
void ms_promise_watch(MsPromise id, uint64_t token);
int64_t ms_promise_watch_outcome(MsPromise id, uint64_t token);
void ms_promises_teardown(void);

/* ---- remote promise ops (promise_end.c) ---- */

#define MS_MAIL_ASK 0x40u
#define MS_MAIL_WATCH 0x41u
#define MS_MAIL_START 0x44u

bool ms_remote_done(MsPromise id);
int64_t ms_remote_wait(MsPromise id, int64_t timeout_ns);
bool ms_remote_take(MsPromise id, const MsTypeDesc *desc, uint8_t *out);
void ms_remote_cancel(MsPromise id);
void ms_remote_limit(MsPromise id, int64_t timeout_ns);
bool ms_remote_end(MsPromise id);
void ms_remote_drop(MsPromise id);
MsFaultText ms_remote_fault_report(MsPromise id);
MsPromiseProbe ms_remote_probe(MsPromise id);
void ms_remote_on_cancel(MsPromise id, int64_t cancel);
void ms_remote_set_grouped(MsPromise id, bool grouped);
bool ms_remote_run_inline(MsPromise id);
bool ms_remote_watch_post(MsPromise id, uint64_t token);
void ms_remote_serve(MsMail *mail);
void ms_remote_watch(MsMail *mail);

/* ---- wait groups & cancel switches (group.c) ---- */

enum { MS_GROUP_JOINED_ALL = 1, MS_GROUP_JOINED_PARTLY = 2 };
enum { MS_RUN_NOTHING = 0, MS_RUN_RAN = 1, MS_RUN_INTERRUPTED = 2, MS_RUN_DONE = 3 };

int64_t ms_group_new(void);
int64_t ms_group_join(int64_t group, const MsPromise *ids, size_t count, size_t from);
int64_t ms_group_next(int64_t group);
int64_t ms_group_poll(int64_t group);
void ms_group_free(int64_t group);
int64_t ms_promise_run_watched(MsPromise id, int64_t group, const MsPromise *ids, size_t count, size_t from);
void ms_group_finished(MsPromise id, bool failed);
void ms_group_member_remote(MsPromise id);
void ms_group_hooks(MsSchedHooks *hooks) MS_NONNULL;
void ms_groups_teardown(void);

#define MS_MAIL_SWITCH 0x42u
#define MS_MAIL_CANCEL_ID 0x43u
enum { SWITCH_FIRE = 1, SWITCH_REGISTER, SWITCH_UNREGISTER, SWITCH_FREE };

int64_t ms_cancel_new(void);
void ms_cancel_fire(int64_t id);
bool ms_cancel_fired(int64_t id);
void ms_cancel_free(int64_t id);
bool ms_cancel_register(int64_t id, MsPromise promise);
void ms_cancel_unregister(int64_t id, MsPromise promise);
void ms_cancel_serve(MsMail *mail);
void ms_cancel_teardown(void);

/* ---- exported program ABI (promise_wait.c) ---- */

int64_t msrt_cancel_new(void);
void msrt_cancel_fire(int64_t id);
uint8_t msrt_cancel_fired(int64_t id);
void msrt_cancel_free(int64_t id);

int64_t msrt_group_new(void);
void msrt_group_free(int64_t group);
int64_t msrt_group_next(int64_t group);
int64_t msrt_group_poll(int64_t group);
int64_t msrt_group_join(int64_t group, const MsList *ids, int64_t from);

void msrt_promise_cancel(int64_t id);
int64_t msrt_promise_defer(MsObj *work);
uint8_t msrt_promise_done(int64_t id);
void msrt_promise_drop(int64_t id);
uint8_t msrt_promise_close(int64_t id);
void msrt_promise_fault_report(int64_t id, MsString *out);
void msrt_promise_limit(int64_t id, int64_t timeout_ns);
void msrt_promise_on_cancel(int64_t id, int64_t cancel);
/* ms-sig: msrt_promise_put(id: i64, value: *mut u8, d: ValueDesc, failed: i64) @end */
void msrt_promise_put(int64_t id, uint8_t *value, const MsTypeDesc *d, int64_t failed);
int64_t msrt_promise_run_watched(int64_t id, int64_t group, const MsList *ids, int64_t from);
int64_t msrt_promise_sleep(int64_t ns);
int64_t msrt_promise_start(MsObj *work, const MsString *site);
int64_t msrt_promise_start_here(MsObj *work, const MsString *site);
int64_t msrt_promise_start_idle(MsObj *work, const MsString *site);
int64_t msrt_promise_start_spread(MsObj *work, const MsString *site);
uint8_t msrt_promise_result(int64_t id, const MsTypeDesc *d, uint8_t *out);
uint8_t msrt_promise_take(int64_t id, const MsTypeDesc *d, uint8_t *out);
int64_t msrt_promise_wait(int64_t id, int64_t timeout_ns);
int64_t msrt_promise_wait_any(const MsList *ids, int64_t timeout_ns);

#endif

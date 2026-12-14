/* promise.h: promises, wait groups, cancel switches, and promise/group/cancel ABI. */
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
bool ms_promise_run_inline(MsPromise id);
int64_t ms_promise_wait_any(const MsPromise *ids, size_t count, int64_t timeout_ns);

MsPromise ms_promise_start(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_here(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_spread(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_start_idle(MsObj *closure, const MsString *site) MS_NONNULL_ARGS(1);
MsPromise ms_promise_defer(MsObj *closure) MS_NONNULL_ARGS(1);
MsPromise ms_promise_sleep(int64_t ns);

/* ---- cross-isolate mail opcodes ---- */

#define MS_MAIL_SWITCH 0x42u
#define MS_MAIL_CANCEL_ID 0x43u
#define MS_MAIL_START 0x44u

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
void ms_groups_teardown(void);

enum { SWITCH_FIRE = 1, SWITCH_REGISTER, SWITCH_UNREGISTER, SWITCH_FREE };

int64_t ms_cancel_new(void);
void ms_cancel_fire(int64_t id);
bool ms_cancel_fired(int64_t id);
void ms_cancel_free(int64_t id);
bool ms_cancel_register(int64_t id, MsPromise promise);
void ms_cancel_unregister(int64_t id, MsPromise promise);
void ms_cancel_serve(MsMail *mail);
void ms_cancel_teardown(void);

#endif

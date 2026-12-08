/* The program ABI of promises, wait groups and cancel switches, by exported name, over the table in promise.c.
 * Every function is a thin conversion; the behavior is documented where it is implemented. */
#ifndef MS_RUNTIME_CORE_PROMISE_ABI_H
#define MS_RUNTIME_CORE_PROMISE_ABI_H

#include <stdint.h>

#include "base/desc.h"
#include "base/list.h"
#include "base/string.h"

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
/* ms-sig: msrt_promise_defer(work: *mut Closure) -> i64 @end */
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
/* ms-sig: msrt_promise_start(work: *mut Closure, site: *const StrVal) -> i64 */
int64_t msrt_promise_start(MsObj *work, const MsString *site);
/* ms-sig: msrt_promise_start_here(work: *mut Closure, site: *const StrVal) -> i64 */
int64_t msrt_promise_start_here(MsObj *work, const MsString *site);
/* ms-sig: msrt_promise_start_idle(work: *mut Closure, site: *const StrVal) -> i64 */
int64_t msrt_promise_start_idle(MsObj *work, const MsString *site);
/* ms-sig: msrt_promise_start_spread(work: *mut Closure, site: *const StrVal) -> i64 */
int64_t msrt_promise_start_spread(MsObj *work, const MsString *site);
/* Waits for `id` without a limit and moves its value out: 0 when it ended any other way, which a wait then names. */
/* ms-sig: msrt_promise_result(id: i64, d: ValueDesc, out: *mut u8) -> u8 */
uint8_t msrt_promise_result(int64_t id, const MsTypeDesc *d, uint8_t *out);
/* ms-sig: msrt_promise_take(id: i64, d: ValueDesc, out: *mut u8) -> u8 */
uint8_t msrt_promise_take(int64_t id, const MsTypeDesc *d, uint8_t *out);
int64_t msrt_promise_wait(int64_t id, int64_t timeout_ns);
int64_t msrt_promise_wait_any(const MsList *ids, int64_t timeout_ns);

#endif

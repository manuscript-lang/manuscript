/* The faults and shields generated code calls by exported name, over the C fault path
 * (fault.h) and the running task's unwind state (unwind.h). */
#ifndef MS_RUNTIME_CORE_FAULT_ABI_H
#define MS_RUNTIME_CORE_FAULT_ABI_H

#include <stdint.h>

#include "base/string.h"

/* ---- raising ---- */

/* The faults a compiled check posts when it has an exit to leave by: they build the report and return. */
void msrt_post_int_overflow(void);
void msrt_post_int_range(void);
void msrt_post_div_zero(void);
void msrt_post_rem_zero(void);
void msrt_post_div_overflow(int64_t a, int64_t b);
void msrt_post_unwrap_none(void);

MS_NORETURN void msrt_fault_posted(void);

/* ms-sig: msrt_panic(message: *const StrVal) @end */
void msrt_panic(const MsString *message);
MS_NORETURN void msrt_fault_int_overflow(void);
MS_NORETURN void msrt_fault_int_range(void);

/* ---- shields and cancellation ---- */

/* ms-sig: msrt_shield_enter() @end */
void msrt_shield_enter(void);
/* ms-sig: msrt_shield_exit() @end */
void msrt_shield_exit(void);
/* The program's modules branch on `unwinding` after a call that can park. */
/* ms-sig: msrt_unwinding_pause() @domain=unwind @end */
void msrt_unwinding_pause(void);
/* ms-sig: msrt_unwinding_resume() @domain=unwind @end */
void msrt_unwinding_resume(void);
/* ms-sig: msrt_unwinding() -> u8 @domain=unwind @end */
uint8_t msrt_unwinding(void);
/* Where compiled code receives a native's failing `status`: ends the call as cancelled (ms_cancel_deliver) when
 * the status is MS_STATUS_CANCELLED or the task has a stop pending, so a layer that turned the cancel into another
 * failure does not hide it. Otherwise it does nothing. */
/* ms-sig: msrt_native_failed(status: u8) @domain=unwind @end */
void msrt_native_failed(uint8_t status);

#endif

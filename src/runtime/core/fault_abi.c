/* The exported fault and shield entry points. See fault_abi.h. */
#include "runtime/core/fault_abi.h"

#include "abi/status.h"

#include "base/strbuild.h"
#include "runtime/core/scheduler.h"

/* ---- raising ---- */

void msrt_panic(const MsString *message) {
  ms_fault_post(MS_FAULT_KIND_FAULT, ms_string_span(message)); /* returns: the caller leaves by its exit */
}

void msrt_fault_int_overflow(void) {
  ms_fault_text(MS_FAULT_KIND_OVERFLOW,
                "Int overflow; the result does not fit in signed 64 bits, so bound the operands or use BigInt");
}

void msrt_fault_int_range(void) {
  ms_fault_text(MS_FAULT_KIND_OVERFLOW,
                "Int overflow; the result does not fit the sized integer type's range, so bound the operands or use a "
                "wider type");
}

void msrt_post_int_overflow(void) {
  ms_fault_post_text(MS_FAULT_KIND_OVERFLOW,
                     "Int overflow; the result does not fit in signed 64 bits, so bound the operands or use BigInt");
}

void msrt_post_int_range(void) {
  ms_fault_post_text(MS_FAULT_KIND_OVERFLOW,
                     "Int overflow; the result does not fit the sized integer type's range, so bound the operands or "
                     "use a wider type");
}

void msrt_post_div_zero(void) {
  ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "division by zero; right must be nonzero, found 0");
}

void msrt_post_rem_zero(void) {
  ms_fault_post_text(MS_FAULT_KIND_DIVISION_BY_ZERO, "remainder by zero; right must be nonzero, found 0");
}

void msrt_post_div_overflow(int64_t a, int64_t b) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "division overflow; found left ");
  ms_strbuild_append_i64(&text, a);
  ms_strbuild_append_text(&text, " and right ");
  ms_strbuild_append_i64(&text, b);
  ms_strbuild_append_text(&text, "; result must be between -9223372036854775808 and 9223372036854775807");
  ms_fault_post_built(MS_FAULT_KIND_OVERFLOW, &text);
}

void msrt_post_unwrap_none(void) {
  ms_fault_post_text(MS_FAULT_KIND_FAULT, "called Optional.get() on none; check is_some first, or use get_or(default)");
}

/* A posted fault that nothing can leave by (a check inside an exit, or in a function that only unwinds): the program
 * ends with its report. */
void msrt_fault_posted(void) {
  MsUnwind *const unwind = &ms_task_running()->unwind;
  MsFaultText text = unwind->pending;
  unwind->pending = (MsFaultText){0};
  ms_fault_exit(&text);
}

/* ---- shields and cancellation ---- */

void msrt_shield_enter(void) { ms_shield_enter(); }
void msrt_shield_exit(void) { ms_shield_exit(); }

void msrt_unwinding_pause(void) { (void)ms_unwinding_take(); }
void msrt_unwinding_resume(void) { ms_cancel_deliver(); }
uint8_t msrt_unwinding(void) { return ms_unwinding() ? 1 : 0; }

void msrt_native_failed(uint8_t status) {
  if (status == MS_STATUS_CANCELLED || ms_cancel_flag() != 0) {
    ms_cancel_deliver();
  }
}

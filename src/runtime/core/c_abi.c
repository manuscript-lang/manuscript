/* C ABI runtime helpers: immediate errno / GetLastError capture for `CErrno[T]` and `CLastError[T]`. */
#include "runtime/core/c_abi.h"

#include "runtime/core/fault.h"
#include "runtime/core/scheduler.h"

#include <errno.h>

#ifdef _WIN32
#include <windows.h>
#endif

int32_t msrt_c_errno(void) { return (int32_t)errno; }

uint32_t msrt_c_last_error(void) {
#ifdef _WIN32
  return (uint32_t)GetLastError();
#else
  return (uint32_t)errno;
#endif
}

void msrt_c_callback_enter(void) {
  if (ms_sched_if_any() == NULL) {
    ms_fault_fatal(MS_FAULT_KIND_FAULT, ms_span_of_text("a C callback ran on a thread the Manuscript runtime does not own"));
  }
}

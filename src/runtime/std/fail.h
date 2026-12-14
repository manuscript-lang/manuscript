/* runtime/std/fail.h: OS failure mapping to ABI statuses and cancellation checks. */
#ifndef MS_RUNTIME_STD_FAIL_H
#define MS_RUNTIME_STD_FAIL_H

#include "abi/err_text.h"
#include "abi/status.h"
#include "base/string.h"

bool ms_std_cancelled(void);
uint8_t ms_std_status_at(uint8_t status, MsSpan detail, MsErr *err);
static inline uint8_t ms_std_status(uint8_t status, MsErr *err) {
  return ms_std_status_at(status, ms_span_of(NULL, 0), err);
}
uint8_t ms_std_text(const char *text, MsErr *err);
uint8_t ms_std_uv_at(int code, const char *operation, MsSpan name, MsSpan detail, MsErr *err);
static inline uint8_t ms_std_uv(int code, const char *operation, MsSpan name, MsErr *err) {
  return ms_std_uv_at(code, operation, name, ms_span_of(NULL, 0), err);
}
uint8_t ms_std_uv_text(int code, const char *operation, MsSpan name, MsErr *err);
uint8_t ms_std_kill(int code, MsErr *err);
void ms_process_signal_deliver(int sig);

#endif

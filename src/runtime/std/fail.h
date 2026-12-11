/* runtime/std/fail.h: OS failure mapping to ABI statuses and cancellation checks. */
#ifndef MS_RUNTIME_STD_FAIL_H
#define MS_RUNTIME_STD_FAIL_H

#include "abi/err_text.h"
#include "abi/status.h"
#include "base/string.h"

typedef struct MsFail {
  uint8_t status;
  MsString message;
} MsFail;

MsFail ms_fail_new(void);
bool ms_fail_failed(const MsFail *fail);
void ms_fail_free(MsFail *fail);
void ms_fail_status(MsFail *fail, uint8_t status);
void ms_fail_text(MsFail *fail, const char *text);
void ms_fail_uv(MsFail *fail, int code, const char *operation, MsSpan name);
void ms_fail_uv_text(MsFail *fail, int code, const char *operation, MsSpan name);
uint8_t ms_fail_kill(int code, MsErr *err);
bool ms_fail_cancel_requested(void);
bool ms_fail_poll_cancel(MsFail *fail);
uint8_t ms_fail_finish(MsFail *fail, MsErr *err);
uint8_t ms_fail_finish_at(MsFail *fail, MsSpan detail, MsErr *err);
uint8_t ms_fail_finish_with(uint8_t status, MsString *text, MsErr *err);
/* The status of a host call that returned `rc` (0 is success), with its failure text in `err`. */
uint8_t ms_fail_uv_finish(int rc, const char *operation, MsSpan name, MsErr *err);
/* `status`, with no failure text. */
uint8_t ms_fail_status_finish(uint8_t status, MsErr *err);

#endif

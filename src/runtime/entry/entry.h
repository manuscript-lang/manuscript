/* entry.h: process entry (msrt_start), CLI arguments, start timestamp, exit hooks, and stop hooks. */
#ifndef MS_RUNTIME_ENTRY_ENTRY_H
#define MS_RUNTIME_ENTRY_ENTRY_H

#include <stdint.h>

#include "base/list.h"
#include "runtime/core/frames.h"

typedef int64_t (*MsMainFn)(void);
typedef void (*MsExitHook)(void);

void msrt_argv(MsList *out);
int64_t msrt_start_nanos(void);
void msrt_args(MsList *out);
uint8_t msrt_exit_frees(void);
void msrt_process_on_exit(MsExitHook hook);
int64_t msrt_runtime_limit(void);
int msrt_start(MsMainFn main_fn, const MsTables *tables, int argc, const char *const *argv);

/* Stop hooks (ABI ms_on_stop_v1): run on stop thread before the running task is cancelled. */
void *ms_on_stop_v1(void (*function)(void *argument), void *argument);

#endif

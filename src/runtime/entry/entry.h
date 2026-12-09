/* entry.h: process entry (msrt_start), CLI args, exit/stop hooks, and test/bench runtime support. */
#ifndef MS_RUNTIME_ENTRY_ENTRY_H
#define MS_RUNTIME_ENTRY_ENTRY_H

#include <stdbool.h>
#include <stdint.h>

#include "abi/shape.h"
#include "base/list.h"
#include "base/string.h"
#include "runtime/core/frames.h"

typedef int64_t (*MsMainFn)(void);
typedef void (*MsExitHook)(void);

uint8_t msrt_exit_frees(void);
void msrt_process_on_exit(MsExitHook hook);
int msrt_start(MsMainFn main_fn, const MsTables *tables, int argc, const char *const *argv);
void *ms_on_stop_v1(void (*function)(void *argument), void *argument);

void msrt_test_edge_string(const MsString *text, MsString *out);
void msstd_bench_sink(const MsShapeTable *table, const void *value);

#endif

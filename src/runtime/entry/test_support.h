/* entry/test_support.h: runtime support calls for stdlib/internal/test_runner.ms and benchmarks. */
#ifndef MS_RUNTIME_ENTRY_TEST_SUPPORT_H
#define MS_RUNTIME_ENTRY_TEST_SUPPORT_H

#include <stdbool.h>

#include "abi/shape.h"
#include "base/string.h"

void msrt_test_deadline(bool on);
void msrt_test_record(const MsString *path, const MsString *text);
void msrt_test_capture_fault(int64_t id, MsString *out);
void msrt_test_edge_string(const MsString *text, MsString *out);
void msstd_bench_sink(const MsShapeTable *table, const void *value);

#endif

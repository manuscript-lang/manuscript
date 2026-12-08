/* Separate TU so live-heap tracking constructor links only when memory_usage() is called. */
#define _POSIX_C_SOURCE 200809L
#include <uv.h>
#include "base/alloc.h"
#include "runtime/core/alloc.h"
#include "runtime/std/fail.h"

typedef struct { int64_t heap_used, heap_total, heap_system, external, resident; } MsProcessMemory;
_Static_assert(sizeof(MsProcessMemory) == 40, "MemoryUsage layout");

uint8_t msstd_process_memory_usage(MsProcessMemory *out, MsString *err);

__attribute__((constructor)) static void track_heap(void) { ms_alloc_track_live(); }

uint8_t msstd_process_memory_usage(MsProcessMemory *out, MsString *err) {
  size_t resident = 0;
  const int code = uv_resident_set_memory(&resident);
  MsFail fail = ms_fail_new();
  if (code != 0) ms_fail_uv(&fail, code, "resident memory", ms_span_of(NULL, 0));
  else {
    int64_t used = 0, committed = 0;
    ms_core_heap_stats(&used, &committed);
    const int64_t total = resident > (size_t)INT64_MAX ? 0 : (int64_t)resident;
    *out = (MsProcessMemory){used, committed, committed, total > committed ? total - committed : 0, total};
  }
  return ms_fail_finish(&fail, err);
}

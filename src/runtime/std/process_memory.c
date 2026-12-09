/* Separate TU so live-heap tracking constructor links only when memory_usage() is called. */
#include "base/alloc.h"
#include "runtime/core/alloc.h"

void ms_process_heap_stats(int64_t *used, int64_t *committed);

__attribute__((constructor)) static void track_heap(void) { ms_alloc_track_live(); }

void ms_process_heap_stats(int64_t *used, int64_t *committed) { ms_core_heap_stats(used, committed); }

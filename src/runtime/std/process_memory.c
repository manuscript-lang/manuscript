/* Separate TU so live-heap tracking constructor links only when memory_usage() is called. */
#include "base/alloc.h"
#include "base/heap.h"

__attribute__((constructor)) static void track_heap(void) { ms_alloc_track_live(); }

void ms_process_heap_stats(int64_t *used, int64_t *committed) {
  *used = ms_alloc_live_bytes();
  *committed = ms_heap_committed();
}

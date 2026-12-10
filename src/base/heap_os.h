/* base/heap_os.h: the operating-system side of the heap (heap.c): address space that is 8 MiB aligned, committed
 * lazily, and grown without copying where the system can remap. Nothing here allocates. */
#ifndef MS_BASE_HEAP_OS_H
#define MS_BASE_HEAP_OS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { MS_HEAP_SEGMENT_SIZE = 8 << 20, MS_HEAP_GRANULE = 64 << 10 };

/* `reserve` bytes of address space at an address that is a multiple of MS_HEAP_SEGMENT_SIZE, the first `commit` bytes
 * readable and writable (reserve and commit are multiples of MS_HEAP_GRANULE). NULL when the system refuses. */
void *ms_heap_os_map(size_t reserve, size_t commit);
/* Makes [base, base + size) usable (a no-op where mapped memory is already usable). False when refused. */
bool ms_heap_os_commit(void *base, size_t size);
/* Gives the pages of [base, base + size) back to the system; their content is unspecified when used again (zero on
 * Linux and Windows, possibly the old bytes on macOS). */
void ms_heap_os_decommit(void *base, size_t size);
void ms_heap_os_unmap(void *base, size_t reserve);
/* Moves a mapping to a larger aligned reservation without copying its pages: the new base, or NULL where the
 * system cannot (Linux only; the caller then copies). */
void *ms_heap_os_grow(void *base, size_t old_reserve, size_t new_reserve);

#endif

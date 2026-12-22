/* base/heap_impl.h: what heap.c (small blocks) and heap_large.c (blocks above 64 KiB) share. Not for other files. */
#ifndef MS_BASE_HEAP_IMPL_H
#define MS_BASE_HEAP_IMPL_H

#include <stdatomic.h>
#include <stdbool.h>

#include "base/heap.h"
#include "base/heap_os.h"

enum { HEAP_KIND_SMALL = 1, HEAP_KIND_MEDIUM = 2, HEAP_KIND_LARGE = 3 };
#if defined(__APPLE__) && defined(__aarch64__)
enum { HEAP_MAX_SMALL = 64 << 10, HEAP_LARGE_HEADER = 16384 };
#else
enum { HEAP_MAX_SMALL = 64 << 10, HEAP_LARGE_HEADER = 4096 };
#endif

#define HEAP_SEGMENT_MASK (~(uintptr_t)(MS_HEAP_SEGMENT_SIZE - 1))

/* The first words of every 8 MiB aligned mapping: a segment (heap.c) opens with the same kind word. */
typedef struct HeapLarge {
  uint32_t kind;
  size_t reserve; /* address space from the base */
  size_t committed; /* bytes from the base that are usable */
} HeapLarge;

/* `size` bytes in a mapping of its own; `grow` reserves room to extend in place. *zeroed tells whether the block
 * is known to read as zero. */
void *ms_heap_large_alloc(size_t size, bool grow, bool *zeroed);
/* Resizes in place or by remapping; NULL (block kept) when the system refuses. */
void *ms_heap_large_realloc(void *block, size_t size);
void ms_heap_large_free(void *block);
size_t ms_heap_large_usable(const void *block);

/* Milliseconds on a clock that wraps (never 0), and whether a stamp taken from it is older than the decay. */
uint32_t ms_heap_now_ms(void);
bool ms_heap_aged(uint32_t stamp, uint32_t now);
/* Unmaps cached large blocks that sat idle for the decay. */
void ms_heap_large_purge(uint32_t now);
void ms_heap_large_lock(void); /* for fork: hold every heap lock across it */
void ms_heap_large_unlock(void);

/* The counter behind ms_heap_committed. */
void ms_heap_committed_add(int64_t delta);

#endif

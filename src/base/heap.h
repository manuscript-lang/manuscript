/* base/heap.h: Manuscript's own allocator, behind ms_alloc (base/alloc.h).
 *
 * Memory comes in 8 MiB aligned segments, so a block's segment is its address with the low 23 bits cleared and a
 * free needs no lookup. A small segment holds 64 KiB pages and a medium one 512 KiB pages; each page serves one size
 * class (16 bytes to 64 KiB, at most 25% slack). A block above 64 KiB is its own mapping: it grows in place inside
 * a reservation and moves between reservations without copying (Linux mremap), so a list that doubles to tens of
 * MiB never copies or refaults its pages.
 *
 * Each thread allocates from its own heap with no atomics on the fast path. A block freed by another thread is pushed
 * onto its page's atomic list and taken back by the owner. A thread that ends hands its segments to a shared list
 * that the next thread short of room adopts. Nothing here calls ms_alloc or libc malloc. */
#ifndef MS_BASE_HEAP_H
#define MS_BASE_HEAP_H

#include <stddef.h>
#include <stdint.h>

/* NULL when the system is out of memory. Sizes are checked by the caller. */
void *ms_heap_alloc(size_t size);
void *ms_heap_alloc_zeroed(size_t size);
void *ms_heap_realloc(void *block, size_t size); /* NULL block allocates; NULL result keeps the old block */
void ms_heap_free(void *block); /* NULL is allowed */
/* The bytes a block can hold (at least what was asked for). */
size_t ms_heap_usable(const void *block);
/* Bytes mapped and usable from the system now (segments and large blocks), every thread. */
int64_t ms_heap_committed(void);

/* Free memory idle for `ms` milliseconds goes back to the system (default 1000); 0 gives it back at the next slow path. */
void ms_heap_set_decay_ms(uint32_t ms);
void ms_heap_lock_all(void); /* around fork (pthread_atfork): holds every heap lock */
void ms_heap_unlock_all(void);

/* Bytes of free heap pages whose memory has gone back to the system (they are recommitted when handed out again). */
int64_t ms_heap_purged(void);

#endif

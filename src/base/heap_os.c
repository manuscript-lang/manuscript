/* Owns the address-space calls of the heap (see heap_os.h): mmap and mremap on POSIX, VirtualAlloc on Windows. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "base/heap_os.h"

#include <stdatomic.h>

/* One bit per 8 MiB cell of the lower 128 TiB (2 MiB of untouched zero pages): set while a mapping of at least a
 * segment starts in the cell. A block pointer lies in the first cell of its mapping, which no other mapping shares. */
enum { CELL_SHIFT = 23, CELL_BITS = 47 - CELL_SHIFT };
static _Atomic uint64_t cells[((size_t)1 << CELL_BITS) / 64];

static void cell_mark(const void *base, size_t reserve, bool on) {
  if (reserve < MS_HEAP_SEGMENT_SIZE) return;
  const size_t cell = (size_t)((uintptr_t)base >> CELL_SHIFT);
  if (cell >= ((size_t)1 << CELL_BITS)) return;
  const uint64_t bit = (uint64_t)1 << (cell % 64);
  if (on)
    atomic_fetch_or_explicit(&cells[cell / 64], bit, memory_order_release);
  else
    atomic_fetch_and_explicit(&cells[cell / 64], ~bit, memory_order_release);
}

bool ms_heap_owns(const void *block) {
  const size_t cell = (size_t)((uintptr_t)block >> CELL_SHIFT);
  if (cell >= ((size_t)1 << CELL_BITS)) return false;
  return (atomic_load_explicit(&cells[cell / 64], memory_order_acquire) >> (cell % 64) & 1) != 0;
}

#ifdef _WIN32
#include <windows.h>

void *ms_heap_os_map(size_t reserve, size_t commit) {
  for (int attempt = 0; attempt < 16; attempt++) {
    uint8_t *probe = VirtualAlloc(NULL, reserve + MS_HEAP_SEGMENT_SIZE, MEM_RESERVE, PAGE_NOACCESS);
    if (probe == NULL) return NULL;
    uint8_t *aligned =
        (uint8_t *)(((uintptr_t)probe + MS_HEAP_SEGMENT_SIZE - 1) & ~(uintptr_t)(MS_HEAP_SEGMENT_SIZE - 1));
    VirtualFree(probe, 0, MEM_RELEASE);
    uint8_t *got = VirtualAlloc(aligned, reserve, MEM_RESERVE, PAGE_NOACCESS); /* another thread may have taken it */
    if (got == NULL) continue;
    if (VirtualAlloc(got, commit, MEM_COMMIT, PAGE_READWRITE) == NULL) {
      VirtualFree(got, 0, MEM_RELEASE);
      return NULL;
    }
    cell_mark(got, reserve, true);
    return got;
  }
  return NULL;
}

bool ms_heap_os_commit(void *base, size_t size) { return VirtualAlloc(base, size, MEM_COMMIT, PAGE_READWRITE) != NULL; }
void ms_heap_os_decommit(void *base, size_t size) { VirtualFree(base, size, MEM_DECOMMIT); }
void ms_heap_os_unmap(void *base, size_t reserve) {
  cell_mark(base, reserve, false);
  VirtualFree(base, 0, MEM_RELEASE);
}
void *ms_heap_os_grow(void *base, size_t old_reserve, size_t new_reserve) {
  (void)base;
  (void)old_reserve;
  (void)new_reserve;
  return NULL;
}
#else
#include <sys/mman.h>

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

/* An aligned anonymous mapping: one over-sized mapping with the unaligned head and tail given back. */
static uint8_t *map_aligned(size_t reserve) {
  const size_t span = reserve + MS_HEAP_SEGMENT_SIZE;
  uint8_t *raw = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (raw == MAP_FAILED) return NULL;
  uint8_t *aligned = (uint8_t *)(((uintptr_t)raw + MS_HEAP_SEGMENT_SIZE - 1) & ~(uintptr_t)(MS_HEAP_SEGMENT_SIZE - 1));
  const size_t head = (size_t)(aligned - raw);
  if (head != 0) munmap(raw, head);
  const size_t tail = span - head - reserve;
  if (tail != 0) munmap(aligned + reserve, tail);
  return aligned;
}

void *ms_heap_os_map(size_t reserve, size_t commit) {
  (void)commit; /* untouched pages cost nothing until used */
  uint8_t *base = map_aligned(reserve);
  if (base != NULL) cell_mark(base, reserve, true);
  return base;
}

bool ms_heap_os_commit(void *base, size_t size) {
  (void)base;
  (void)size;
  return true;
}

void ms_heap_os_decommit(void *base, size_t size) {
#ifdef __linux__
  madvise(base, size, MADV_DONTNEED);
#else
  madvise(base, size, MADV_FREE);
#endif
}

void ms_heap_os_unmap(void *base, size_t reserve) {
  cell_mark(base, reserve, false);
  munmap(base, reserve);
}

void *ms_heap_os_grow(void *base, size_t old_reserve, size_t new_reserve) {
#ifdef __linux__
  uint8_t *target = map_aligned(new_reserve);
  if (target == NULL) return NULL;
  void *moved = mremap(base, old_reserve, new_reserve, MREMAP_MAYMOVE | MREMAP_FIXED, target);
  if (moved == MAP_FAILED) {
    munmap(target, new_reserve);
    return NULL;
  }
  cell_mark(base, old_reserve, false);
  cell_mark(moved, new_reserve, true);
  return moved;
#else
  (void)base;
  (void)old_reserve;
  (void)new_reserve;
  return NULL;
#endif
}
#endif

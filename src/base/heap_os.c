/* Owns the address-space calls of the heap (see heap_os.h): mmap and mremap on POSIX, VirtualAlloc on Windows. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "base/heap_os.h"

#include <stdatomic.h>
#include <string.h>

/* One bit per 8 MiB cell of a 57-bit address space (the widest user space any supported CPU gives), in two levels so
 * only the leaves that mappings reach cost memory: set while a mapping of at least a segment starts in the cell. A
 * block pointer lies in the first cell of its mapping, which no other mapping shares. Leaves come straight from the
 * OS (the heap cannot call malloc) and live for the process. */
enum { CELL_SHIFT = 23, LEAF_BITS = 16, ROOT_BITS = 57 - CELL_SHIFT - LEAF_BITS };
static void *ms_heap_os_raw_map(size_t bytes);
static void ms_heap_os_raw_unmap(void *base, size_t bytes);
static _Atomic(_Atomic uint64_t *) roots[(size_t)1 << ROOT_BITS];

static _Atomic uint64_t *leaf_of(size_t cell, bool create) {
  const size_t root = cell >> LEAF_BITS;
  if (root >= ((size_t)1 << ROOT_BITS)) return NULL;
  _Atomic uint64_t *leaf = atomic_load_explicit(&roots[root], memory_order_acquire);
  if (leaf != NULL || !create) return leaf;
  const size_t bytes = ((size_t)1 << LEAF_BITS) / 8;
  _Atomic uint64_t *fresh = ms_heap_os_raw_map(bytes);
  if (fresh == NULL) return NULL;
  _Atomic uint64_t *expected = NULL;
  if (atomic_compare_exchange_strong_explicit(&roots[root], &expected, fresh, memory_order_acq_rel,
                                              memory_order_acquire))
    return fresh;
  ms_heap_os_raw_unmap(fresh, bytes);
  return expected;
}

/* False when the table cannot record the mapping; the caller must then fail the mapping rather than leave it unseen. */
static bool cell_mark(const void *base, size_t reserve, bool on) {
  if (reserve < MS_HEAP_SEGMENT_SIZE) return true;
  const size_t cell = (size_t)((uintptr_t)base >> CELL_SHIFT);
  _Atomic uint64_t *leaf = leaf_of(cell, on);
  if (leaf == NULL) return !on;
  const size_t at = cell & (((size_t)1 << LEAF_BITS) - 1);
  const uint64_t bit = (uint64_t)1 << (at % 64);
  if (on)
    atomic_fetch_or_explicit(&leaf[at / 64], bit, memory_order_release);
  else
    atomic_fetch_and_explicit(&leaf[at / 64], ~bit, memory_order_release);
  return true;
}

bool ms_heap_owns(const void *block) {
  const size_t cell = (size_t)((uintptr_t)block >> CELL_SHIFT);
  const _Atomic uint64_t *leaf = leaf_of(cell, false);
  if (leaf == NULL) return false;
  const size_t at = cell & (((size_t)1 << LEAF_BITS) - 1);
  return (atomic_load_explicit(&leaf[at / 64], memory_order_acquire) >> (at % 64) & 1) != 0;
}

#ifdef _WIN32
#include <windows.h>

/* One reservation, never freed and taken again. Windows cannot free the unaligned head of a reservation, and
 * reserving at an address found by probing races with every other thread that probes (they all find the same hole;
 * measured: sixteen lost rounds in a row under the heap's own stress test, and a NULL from ms_heap_alloc). So the
 * span is reserved once, the base is rounded up inside it, and a committed page just before the base keeps the
 * span's start for the release. The slack is address space only. */
enum { SPAN_TAG = 4096 };

void *ms_heap_os_map(size_t reserve, size_t commit) {
  if (reserve > SIZE_MAX - MS_HEAP_SEGMENT_SIZE - SPAN_TAG) return NULL;
  uint8_t *span = VirtualAlloc(NULL, reserve + MS_HEAP_SEGMENT_SIZE + SPAN_TAG, MEM_RESERVE, PAGE_NOACCESS);
  if (span == NULL) return NULL;
  uint8_t *base =
      (uint8_t *)(((uintptr_t)span + SPAN_TAG + MS_HEAP_SEGMENT_SIZE - 1) & ~(uintptr_t)(MS_HEAP_SEGMENT_SIZE - 1));
  uint8_t *tag = base - SPAN_TAG;
  if (VirtualAlloc(tag, SPAN_TAG, MEM_COMMIT, PAGE_READWRITE) == NULL ||
      VirtualAlloc(base, commit, MEM_COMMIT, PAGE_READWRITE) == NULL || !cell_mark(base, reserve, true)) {
    VirtualFree(span, 0, MEM_RELEASE);
    return NULL;
  }
  memcpy(tag, &span, sizeof span);
  return base;
}

static void *ms_heap_os_raw_map(size_t bytes) {
  return VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}
static void ms_heap_os_raw_unmap(void *base, size_t bytes) {
  (void)bytes;
  VirtualFree(base, 0, MEM_RELEASE);
}

bool ms_heap_os_commit(void *base, size_t size) { return VirtualAlloc(base, size, MEM_COMMIT, PAGE_READWRITE) != NULL; }
void ms_heap_os_decommit(void *base, size_t size) { VirtualFree(base, size, MEM_DECOMMIT); }
void ms_heap_os_unmap(void *base, size_t reserve) {
  cell_mark(base, reserve, false);
  void *span;
  memcpy(&span, (uint8_t *)base - SPAN_TAG, sizeof span);
  VirtualFree(span, 0, MEM_RELEASE);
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
  if (reserve > SIZE_MAX - MS_HEAP_SEGMENT_SIZE) return NULL;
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
  if (base == NULL || cell_mark(base, reserve, true)) return base;
  munmap(base, reserve);
  return NULL;
}

static void *ms_heap_os_raw_map(size_t bytes) {
  void *got = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  return got == MAP_FAILED ? NULL : got;
}
static void ms_heap_os_raw_unmap(void *base, size_t bytes) { munmap(base, bytes); }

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
  if (!cell_mark(target, new_reserve, true)) {
    munmap(target, new_reserve);
    return NULL;
  }
  /* The old range is unmarked before mremap releases it: once released another thread may map and mark it. */
  cell_mark(base, old_reserve, false);
  void *moved = mremap(base, old_reserve, new_reserve, MREMAP_MAYMOVE | MREMAP_FIXED, target);
  if (moved == MAP_FAILED) {
    cell_mark(base, old_reserve, true);
    cell_mark(target, new_reserve, false);
    munmap(target, new_reserve);
    return NULL;
  }
  return moved;
#else
  (void)base;
  (void)old_reserve;
  (void)new_reserve;
  return NULL;
#endif
}
#endif

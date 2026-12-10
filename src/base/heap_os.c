/* Owns the address-space calls of the heap (see heap_os.h): mmap and mremap on POSIX, VirtualAlloc on Windows. */
#ifndef _WIN32
#define _GNU_SOURCE
#endif
#include "base/heap_os.h"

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
    return got;
  }
  return NULL;
}

bool ms_heap_os_commit(void *base, size_t size) { return VirtualAlloc(base, size, MEM_COMMIT, PAGE_READWRITE) != NULL; }
void ms_heap_os_decommit(void *base, size_t size) { VirtualFree(base, size, MEM_DECOMMIT); }
void ms_heap_os_unmap(void *base, size_t reserve) {
  (void)reserve;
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
  return map_aligned(reserve);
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

void ms_heap_os_unmap(void *base, size_t reserve) { munmap(base, reserve); }

void *ms_heap_os_grow(void *base, size_t old_reserve, size_t new_reserve) {
#ifdef __linux__
  uint8_t *target = map_aligned(new_reserve);
  if (target == NULL) return NULL;
  void *moved = mremap(base, old_reserve, new_reserve, MREMAP_MAYMOVE | MREMAP_FIXED, target);
  if (moved == MAP_FAILED) {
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

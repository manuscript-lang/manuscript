/* Owns the blocks above 64 KiB: one aligned mapping each, a 4 KiB header before the data, in-place growth inside a
 * reservation, a remap past it, and a small cache of freed mappings so a loop of 100 KiB blocks does not map each. */
#include <string.h>

#include "base/heap_impl.h"

enum { RESERVE_FACTOR = 4, CACHE_SLOTS = 16, CACHE_MAX_BLOCK = 2 << 20, CACHE_MAX_BYTES = 16 << 20 };

static size_t round_granule(size_t n) { return (n + MS_HEAP_GRANULE - 1) & ~(size_t)(MS_HEAP_GRANULE - 1); }

/* ---- freed-mapping cache ---- */

static atomic_flag cache_lock = ATOMIC_FLAG_INIT;
static HeapLarge *cache_slots[CACHE_SLOTS];
static size_t cache_bytes;

static void cache_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&cache_lock, memory_order_acquire)) {
  }
}
static void cache_release(void) { atomic_flag_clear_explicit(&cache_lock, memory_order_release); }

static bool cache_put(HeapLarge *header) {
#ifdef MS_STATS
  return false; /* unmapped at once, so a read after free faults */
#else
  if (header->reserve > CACHE_MAX_BLOCK) return false;
  bool kept = false;
  cache_acquire();
  if (cache_bytes + header->reserve <= CACHE_MAX_BYTES) {
    for (size_t i = 0; i < CACHE_SLOTS && !kept; i++) {
      if (cache_slots[i] != NULL) continue;
      cache_slots[i] = header;
      cache_bytes += header->reserve;
      kept = true;
    }
  }
  cache_release();
  return kept;
#endif
}

/* A cached mapping of at least `need` bytes and at most a quarter more, or NULL. */
static HeapLarge *cache_take(size_t need) {
  HeapLarge *found = NULL;
  cache_acquire();
  for (size_t i = 0; i < CACHE_SLOTS; i++) {
    HeapLarge *header = cache_slots[i];
    if (header == NULL || header->reserve < need || header->reserve > need + need / 4 + MS_HEAP_GRANULE) continue;
    found = header;
    cache_slots[i] = NULL;
    cache_bytes -= header->reserve;
    break;
  }
  cache_release();
  return found;
}

/* ---- blocks ---- */

static HeapLarge *map_block(size_t reserve, size_t committed) {
  HeapLarge *header = ms_heap_os_map(reserve, committed);
  if (header == NULL) return NULL;
  header->kind = HEAP_KIND_LARGE;
  header->reserve = reserve;
  header->committed = committed;
  ms_heap_committed_add((int64_t)committed);
  return header;
}

static void *data_of(HeapLarge *header) { return (uint8_t *)header + HEAP_LARGE_HEADER; }

void *ms_heap_large_alloc(size_t size, bool grow, bool *zeroed) {
  if (size > SIZE_MAX / 2) return NULL;
  const size_t need = round_granule(HEAP_LARGE_HEADER + size);
  HeapLarge *header = cache_take(need);
  *zeroed = false;
  if (header != NULL) {
    if (need > header->committed) {
      if (!ms_heap_os_commit((uint8_t *)header + header->committed, need - header->committed)) {
        ms_heap_os_unmap(header, header->reserve);
        ms_heap_committed_add(-(int64_t)header->committed);
        return NULL;
      }
      ms_heap_committed_add((int64_t)(need - header->committed));
      header->committed = need;
    }
    return data_of(header);
  }
  if (grow && need <= SIZE_MAX / RESERVE_FACTOR) header = map_block(need * RESERVE_FACTOR, need);
  if (header == NULL) header = map_block(need, need);
  if (header == NULL) return NULL;
  *zeroed = true;
  return data_of(header);
}

size_t ms_heap_large_usable(const void *block) {
  const HeapLarge *header = (const HeapLarge *)((uintptr_t)block & HEAP_SEGMENT_MASK);
  return header->committed - HEAP_LARGE_HEADER;
}

void ms_heap_large_free(void *block) {
  HeapLarge *header = (HeapLarge *)((uintptr_t)block & HEAP_SEGMENT_MASK);
  if (cache_put(header)) return;
  ms_heap_committed_add(-(int64_t)header->committed);
  ms_heap_os_unmap(header, header->reserve);
}

/* The data moves to a new reservation `need` bytes of which are usable: remapped, else copied. */
static HeapLarge *move_block(HeapLarge *old, size_t need, size_t size) {
  size_t reserve = need <= SIZE_MAX / RESERVE_FACTOR ? need * RESERVE_FACTOR : need;
  HeapLarge *moved = ms_heap_os_grow(old, old->reserve, reserve);
  if (moved == NULL && reserve != need) moved = ms_heap_os_grow(old, old->reserve, reserve = need);
  if (moved != NULL) {
    if (!ms_heap_os_commit((uint8_t *)moved + moved->committed, need - moved->committed)) return NULL;
    ms_heap_committed_add((int64_t)(need - moved->committed));
    moved->reserve = reserve;
    moved->committed = need;
    return moved;
  }
  moved = map_block(reserve, need);
  if (moved == NULL && reserve != need) moved = map_block(need, need);
  if (moved == NULL) return NULL;
  memcpy(data_of(moved), data_of(old),
         size < old->committed - HEAP_LARGE_HEADER ? size : old->committed - HEAP_LARGE_HEADER);
  ms_heap_large_free(data_of(old));
  return moved;
}

void *ms_heap_large_realloc(void *block, size_t size) {
  if (size > SIZE_MAX / 2) return NULL;
  HeapLarge *header = (HeapLarge *)((uintptr_t)block & HEAP_SEGMENT_MASK);
  const size_t need = round_granule(HEAP_LARGE_HEADER + size);
  if (need > header->reserve) {
    HeapLarge *moved = move_block(header, need, size);
    return moved == NULL ? NULL : data_of(moved);
  }
  if (need > header->committed) {
    if (!ms_heap_os_commit((uint8_t *)header + header->committed, need - header->committed)) return NULL;
    ms_heap_committed_add((int64_t)(need - header->committed));
    header->committed = need;
  } else if (need <= header->committed / 2) {
    ms_heap_os_decommit((uint8_t *)header + need, header->committed - need);
    ms_heap_committed_add(-(int64_t)(header->committed - need));
    header->committed = need;
  }
  return block;
}

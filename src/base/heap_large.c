/* Owns the blocks above 64 KiB: one aligned mapping each, a 4 KiB header before the data, in-place growth inside a
 * reservation, a remap past it, and a small cache of freed mappings so a loop of 100 KiB blocks does not map each. */
#include <string.h>

#include "base/heap_impl.h"

enum { RESERVE_FACTOR = 4, CACHE_SLOTS = 32, CACHE_MAX_BYTES = 64 << 20 };

static size_t round_granule(size_t n) { return (n + MS_HEAP_GRANULE - 1) & ~(size_t)(MS_HEAP_GRANULE - 1); }

/* A mapping reserves whole segment-sized cells, so no other mapping can share the cell of a block (ms_heap_owns). The extra
 * address space is never touched and costs nothing but address space. */
static size_t round_cell(size_t n) {
  if (n > SIZE_MAX - (MS_HEAP_SEGMENT_SIZE - 1)) return SIZE_MAX; /* no mapping can be that large: the map fails */
  return (n + MS_HEAP_SEGMENT_SIZE - 1) & ~(size_t)(MS_HEAP_SEGMENT_SIZE - 1);
}

/* ---- freed-mapping cache ----
 * A freed block keeps its pages (up to 64 MiB of them in all) so the next large block of that
 * size reuses warm memory instead of faulting a fresh mapping; the oldest entries go back to the system first. The
 * budget counts committed bytes, which is what the cache costs the process. */

/* The counting runtime (MS_STATS) keeps no cache: a freed block is unmapped at once, so a read after free faults. */
#ifdef MS_STATS
#define CACHE_ENABLED false
#else
#define CACHE_ENABLED true
#endif

static atomic_flag cache_lock = ATOMIC_FLAG_INIT;
static HeapLarge *cache_slots[CACHE_SLOTS];
static uint32_t cache_stamps[CACHE_SLOTS]; /* ms_heap_now_ms when the block was cached */
static size_t cache_bytes;

static void cache_acquire(void) {
  while (atomic_flag_test_and_set_explicit(&cache_lock, memory_order_acquire)) {
  }
}
static void cache_release(void) { atomic_flag_clear_explicit(&cache_lock, memory_order_release); }

void ms_heap_large_lock(void) { cache_acquire(); }
void ms_heap_large_unlock(void) { cache_release(); }

static void block_unmap(HeapLarge *header) {
  ms_heap_committed_add(-(int64_t)header->committed);
  ms_heap_os_unmap(header, header->reserve);
}

static bool cache_put(HeapLarge *header) {
  if (!CACHE_ENABLED) return false;
  if (header->committed > CACHE_MAX_BYTES) return false;
  HeapLarge *evicted[CACHE_SLOTS];
  size_t evictions = 0;
  cache_acquire();
  for (;;) {
    size_t oldest = CACHE_SLOTS, empty = CACHE_SLOTS;
    for (size_t i = 0; i < CACHE_SLOTS; i++)
      if (cache_slots[i] == NULL)
        empty = i;
      else if (oldest == CACHE_SLOTS || (int32_t)(cache_stamps[i] - cache_stamps[oldest]) < 0)
        oldest = i;
    if (empty != CACHE_SLOTS && cache_bytes + header->committed <= CACHE_MAX_BYTES) {
      cache_slots[empty] = header;
      cache_stamps[empty] = ms_heap_now_ms();
      cache_bytes += header->committed;
      break;
    }
    evicted[evictions++] = cache_slots[oldest];
    cache_bytes -= cache_slots[oldest]->committed;
    cache_slots[oldest] = NULL;
  }
  cache_release();
  for (size_t i = 0; i < evictions; i++) block_unmap(evicted[i]);
  return true;
}

void ms_heap_large_purge(uint32_t now) {
  if (!CACHE_ENABLED) return;
  HeapLarge *old[CACHE_SLOTS];
  size_t n = 0;
  cache_acquire();
  for (size_t i = 0; i < CACHE_SLOTS; i++) {
    if (cache_slots[i] == NULL || !ms_heap_aged(cache_stamps[i], now)) continue;
    cache_bytes -= cache_slots[i]->committed;
    old[n++] = cache_slots[i];
    cache_slots[i] = NULL;
  }
  cache_release();
  for (size_t i = 0; i < n; i++) block_unmap(old[i]);
}

/* A cached mapping with at least `need` bytes committed, or NULL. A block that is about to grow (`grow`) takes the
 * largest, whole: its warm pages serve the whole growth. Any other takes the smallest that fits, and keeps only its
 * first `need` bytes warm when it is much larger. */
static HeapLarge *cache_take(size_t need, bool grow) {
  HeapLarge *found = NULL;
  cache_acquire();
  for (size_t i = 0; i < CACHE_SLOTS; i++) {
    HeapLarge *header = cache_slots[i];
    if (header == NULL || header->committed < need) continue;
    if (found == NULL || (grow ? header->committed > found->committed : header->committed < found->committed))
      found = header;
  }
  if (found != NULL) {
    for (size_t i = 0; i < CACHE_SLOTS; i++)
      if (cache_slots[i] == found) cache_slots[i] = NULL;
    cache_bytes -= found->committed;
  }
  cache_release();
  if (found != NULL && !grow && found->committed > need + need / 4 + MS_HEAP_GRANULE) {
    ms_heap_os_decommit((uint8_t *)found + need, found->committed - need);
    ms_heap_committed_add(-(int64_t)(found->committed - need));
    found->committed = need;
  }
  return found;
}

/* ---- blocks ---- */

static HeapLarge *map_block(size_t reserve, size_t committed) {
  reserve = round_cell(reserve);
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
  ms_heap_large_purge(ms_heap_now_ms()); /* a thread that only uses large blocks still gives idle ones back */
  const size_t need = round_granule(HEAP_LARGE_HEADER + size);
  HeapLarge *header = cache_take(need, grow);
  *zeroed = false;
  if (header != NULL) return data_of(header); /* committed to `need` or more by cache_take */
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
  if (!cache_put(header)) block_unmap(header);
}

/* The data moves to a new reservation `need` bytes of which are usable: remapped, else copied. */
static HeapLarge *move_block(HeapLarge *old, size_t need, size_t size) {
  size_t reserve = need <= SIZE_MAX / RESERVE_FACTOR ? need * RESERVE_FACTOR : need;
  reserve = round_cell(reserve);
  HeapLarge *moved = ms_heap_os_grow(old, old->reserve, reserve);
  if (moved == NULL && reserve != round_cell(need))
    moved = ms_heap_os_grow(old, old->reserve, reserve = round_cell(need));
  if (moved != NULL) {
    if (!ms_heap_os_commit((uint8_t *)moved + moved->committed, need - moved->committed)) return NULL;
    ms_heap_committed_add((int64_t)(need - moved->committed));
    moved->reserve = reserve;
    moved->committed = need;
    return moved;
  }
  moved = map_block(reserve, need);
  if (moved == NULL && reserve != round_cell(need)) moved = map_block(need, need);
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

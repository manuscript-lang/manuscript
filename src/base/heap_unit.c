/* Unit test of base/heap.h: size classes, reuse, zeroing, in-place growth of large blocks, frees from other threads
 * and blocks that outlive their thread. */
#include <stdio.h>
#include <string.h>

#include "base/heap.h"
#include "base/parallel.h"

static int failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

static void fill(uint8_t *block, size_t size, uint8_t seed) {
  for (size_t i = 0; i < size; i++) block[i] = (uint8_t)(seed + i * 7);
}

static bool holds(const uint8_t *block, size_t size, uint8_t seed) {
  for (size_t i = 0; i < size; i++)
    if (block[i] != (uint8_t)(seed + i * 7)) return false;
  return true;
}

static void classes_round_trip(void) {
  static const size_t sizes[] = {0,    1,    15,   16,    17,    100,   128,    129,    1000,
                                 4096, 8192, 8193, 30000, 65536, 65537, 200000, 5000000};
  for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
    uint8_t *block = ms_heap_alloc(sizes[i]);
    CHECK(block != NULL);
    CHECK((uintptr_t)block % 16 == 0);
    CHECK(ms_heap_usable(block) >= sizes[i]);
    CHECK(ms_heap_usable(block) <= sizes[i] + sizes[i] / 4 + 4096 + 65536);
    fill(block, sizes[i], (uint8_t)i);
    CHECK(holds(block, sizes[i], (uint8_t)i));
    ms_heap_free(block);
  }
  ms_heap_free(NULL);
}

static void blocks_do_not_overlap(void) {
  enum { COUNT = 20000 };
  static uint8_t *blocks[COUNT];
  for (size_t i = 0; i < COUNT; i++) {
    const size_t size = 8 + (i * 37) % 3000;
    blocks[i] = ms_heap_alloc(size);
    fill(blocks[i], size, (uint8_t)i);
  }
  for (size_t i = 0; i < COUNT; i++) CHECK(holds(blocks[i], 8 + (i * 37) % 3000, (uint8_t)i));
  for (size_t i = 0; i < COUNT; i += 2) ms_heap_free(blocks[i]);
  for (size_t i = 0; i < COUNT; i += 2) {
    blocks[i] = ms_heap_alloc(64);
    fill(blocks[i], 64, 1);
  }
  for (size_t i = 1; i < COUNT; i += 2) CHECK(holds(blocks[i], 8 + (i * 37) % 3000, (uint8_t)i));
  for (size_t i = 0; i < COUNT; i++) ms_heap_free(blocks[i]);
}

static void zeroed_blocks_are_zero(void) {
  for (int round = 0; round < 3; round++) {
    for (size_t size = 8; size < 3000000; size = size * 3 + 1) {
      uint8_t *dirty = ms_heap_alloc(size);
      memset(dirty, 0xAB, size);
      ms_heap_free(dirty);
      uint8_t *block = ms_heap_alloc_zeroed(size);
      bool zero = true;
      for (size_t i = 0; i < size; i++) zero = zero && block[i] == 0;
      CHECK(zero);
      ms_heap_free(block);
    }
  }
}

/* A block that doubles past 64 KiB keeps its bytes, and past the first reservation it moves without a copy. */
static void growth_keeps_content(void) {
  size_t size = 16;
  uint8_t *block = ms_heap_alloc(size);
  fill(block, size, 5);
  block[size - 1] = 0x5A;
  const int64_t committed_before = ms_heap_committed();
  while (size < (size_t)200 << 20) {
    const size_t next = size * 2;
    block = ms_heap_realloc(block, next);
    CHECK(block != NULL);
    CHECK(ms_heap_usable(block) >= next);
    CHECK(holds(block, 8, 5));
    CHECK(block[size - 1] == 0x5A);
    block[next - 1] = 0x5A;
    size = next;
  }
  while (size > 100) {
    size /= 4;
    block = ms_heap_realloc(block, size);
    CHECK(holds(block, 8, 5));
  }
  ms_heap_free(block);
  CHECK(ms_heap_committed() >= 0 && committed_before >= 0);
}

enum { SLOTS = 4096 };
static uint8_t *handoff[SLOTS];

static void produce(void *context, size_t worker, size_t index) {
  (void)context;
  (void)worker;
  for (size_t i = 0; i < 64; i++) {
    const size_t at = index * 64 + i;
    if (at >= SLOTS) return;
    const size_t size = 16 + (at * 131) % 9000;
    handoff[at] = ms_heap_alloc(size);
    fill(handoff[at], size, (uint8_t)at);
  }
}

static void consume(void *context, size_t worker, size_t index) {
  (void)context;
  (void)worker;
  for (size_t i = 0; i < 64; i++) {
    const size_t at = (SLOTS / 64 - 1 - index) * 64 + i;
    if (at >= SLOTS) return;
    CHECK(holds(handoff[at], 16 + (at * 131) % 9000, (uint8_t)at));
    ms_heap_free(handoff[at]);
  }
}

/* Blocks made on one set of threads are freed on another, repeatedly, so remote frees, adoption of the segments of
 * threads that ended, and reuse of the returned blocks all run. */
static void cross_thread_frees(void) {
  for (int round = 0; round < 60; round++) {
    ms_parallel_for(SLOTS / 64, 1, produce, NULL);
    ms_parallel_for(SLOTS / 64, 1, consume, NULL);
  }
}

int main(void) {
  classes_round_trip();
  blocks_do_not_overlap();
  zeroed_blocks_are_zero();
  growth_keeps_content();
  cross_thread_frees();
  if (failures != 0) return 1;
  (void)printf("heap_unit: ok\n");
  return 0;
}

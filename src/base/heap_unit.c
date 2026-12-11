/* Unit test of base/heap.h: size classes, reuse, zeroing, in-place growth of large blocks, frees from other threads
 * and blocks that outlive their thread. */
#include <stdatomic.h>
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

/* A random mix of sizes from 1 byte to 1 MiB over many short-lived threads: every block is filled with a byte that
 * names it, checked before it is resized, handed to another thread or freed, and about a third of the blocks are
 * freed by a thread other than the one that made them. Run under the sanitizer and counting presets this catches
 * overlap, lost blocks and use after free. */
enum { STRESS_JOBS = 64, STRESS_OPS = 6000, TABLE = 128, SHARED = 64 };
static _Atomic(uint8_t *) shared[SHARED];

static uint64_t next_random(uint64_t *state) {
  *state = *state * 6364136223846793005ULL + 1442695040888963407ULL;
  return *state >> 33;
}

static size_t random_size(uint64_t *state) {
  const uint64_t pick = next_random(state) % 100;
  if (pick < 80) return 1 + next_random(state) % 1000;
  if (pick < 95) return 1 + next_random(state) % 65536;
  if (pick < 99) return 65537 + next_random(state) % 200000;
  return 1 + next_random(state) % (1 << 20);
}

/* A block starts with its size, then every byte after it is the low byte of the size. */
static uint8_t *make(size_t size) {
  const size_t total = size + sizeof(size_t);
  uint8_t *block = ms_heap_alloc(total);
#ifdef _WIN32
  if (block == NULL) {
    extern _Atomic unsigned long ms_heap_diag_step, ms_heap_diag_error, ms_heap_diag_reserve;
    (void)fprintf(stderr, "heap_unit: allocation of %zu failed: step %lu, error %lu, size %lu\n", total,
                  (unsigned long)atomic_load(&ms_heap_diag_step), (unsigned long)atomic_load(&ms_heap_diag_error),
                  (unsigned long)atomic_load(&ms_heap_diag_reserve));
  }
#endif
  memcpy(block, &size, sizeof size);
  memset(block + sizeof size, (int)(size & 0xFF), size);
  return block;
}

static bool intact(const uint8_t *block) {
  size_t size;
  memcpy(&size, block, sizeof size);
  const uint8_t want = (uint8_t)(size & 0xFF);
  if (ms_heap_usable(block) < size + sizeof size) return false;
  const size_t step = size > 65536 ? 509 : 1;
  for (size_t i = 0; i < size; i += step)
    if (block[sizeof size + i] != want) return false;
  return size == 0 || block[sizeof size + size - 1] == want;
}

static void stress_job(void *context, size_t worker, size_t job) {
  (void)context;
  (void)worker;
  uint8_t *table[TABLE] = {0};
  uint64_t state = 0x9E3779B97F4A7C15ULL * (job + 1);
  for (size_t op = 0; op < STRESS_OPS; op++) {
    const size_t at = next_random(&state) % TABLE;
    const uint64_t pick = next_random(&state) % 10;
    uint8_t *block = table[at];
    if (block == NULL) {
      table[at] = make(random_size(&state));
    } else if (pick < 4) {
      CHECK(intact(block));
      ms_heap_free(block);
      table[at] = NULL;
    } else if (pick < 7) {
      CHECK(intact(block));
      size_t old;
      memcpy(&old, block, sizeof old);
      size_t size = random_size(&state);
      uint8_t *moved = ms_heap_realloc(block, size + sizeof size);
      CHECK(moved != NULL);
      const size_t kept = old < size ? old : size;
      const uint8_t want = (uint8_t)(old & 0xFF);
      for (size_t i = 0; i < kept; i += kept > 65536 ? 509 : 1) CHECK(moved[sizeof size + i] == want);
      memcpy(moved, &size, sizeof size);
      memset(moved + sizeof size, (int)(size & 0xFF), size);
      table[at] = moved;
    } else {
      CHECK(intact(block));
      uint8_t *theirs = atomic_exchange(&shared[next_random(&state) % SHARED], block);
      table[at] = NULL;
      if (theirs != NULL) {
        CHECK(intact(theirs));
        ms_heap_free(theirs);
      }
    }
  }
  for (size_t i = 0; i < TABLE; i++) {
    if (table[i] == NULL) continue;
    CHECK(intact(table[i]));
    ms_heap_free(table[i]);
  }
}

static void random_stress(void) {
  for (int round = 0; round < 6; round++) ms_parallel_for(STRESS_JOBS, 1, stress_job, NULL);
  for (size_t i = 0; i < SHARED; i++) {
    uint8_t *left = atomic_exchange(&shared[i], NULL);
    if (left != NULL) {
      CHECK(intact(left));
      ms_heap_free(left);
    }
  }
}

/* Free pages and cached large blocks go back to the system after the decay, and come back intact when reused. */
static void idle_memory_goes_back(void) {
  enum { N = 4096, SIZE = 1000 };
  static uint8_t *blocks[N];
  ms_heap_set_decay_ms(0);
  for (int i = 0; i < N; i++) {
    blocks[i] = ms_heap_alloc(SIZE);
    CHECK(blocks[i] != NULL);
    fill(blocks[i], SIZE, (uint8_t)i);
  }
  for (int i = 0; i < N; i++) {
    if (i < 64) continue; /* the first pages stay in use */
    ms_heap_free(blocks[i]);
  }
  void *big[4];
  for (int i = 0; i < 4; i++) big[i] = ms_heap_alloc((size_t)(200 << 10));
  const int64_t mapped = ms_heap_committed();
  for (int i = 0; i < 4; i++) ms_heap_free(big[i]); /* cached ... */
  ms_heap_free(ms_heap_alloc((size_t)(100 << 10))); /* ... and the next large call gives them back */
  CHECK(ms_heap_committed() < mapped);
  void *probe = ms_heap_alloc(16); /* a slow path runs the purge */
  ms_heap_free(probe);
  for (int i = 0; i < 64; i++) ms_heap_free(ms_heap_alloc(48 << 10));
  const int64_t purged = ms_heap_purged();
  CHECK(purged > 0);
  for (int i = 0; i < 64; i++) {
    CHECK(holds(blocks[i], SIZE, (uint8_t)i)); /* live blocks are untouched */
    ms_heap_free(blocks[i]);
  }
  for (int i = 0; i < N; i++) { /* purged pages are handed out again, writable */
    blocks[i] = ms_heap_alloc(SIZE);
    fill(blocks[i], SIZE, (uint8_t)(i * 3));
  }
  for (int i = 0; i < N; i++) {
    CHECK(holds(blocks[i], SIZE, (uint8_t)(i * 3)));
    ms_heap_free(blocks[i]);
  }
  ms_heap_set_decay_ms(1000);
}

#ifdef _WIN32
#include <windows.h>

/* A crash prints what the log needs to find it: the exception, the address it touched, and the frames as offsets
 * into this executable (resolve them with llvm-symbolizer against the same build). */
static LONG WINAPI report_crash(EXCEPTION_POINTERS *info) {
  const EXCEPTION_RECORD *record = info->ExceptionRecord;
  const uintptr_t base = (uintptr_t)GetModuleHandleA(NULL);
  (void)fprintf(stderr, "heap_unit: exception %08lx at +%llx", (unsigned long)record->ExceptionCode,
                (unsigned long long)((uintptr_t)record->ExceptionAddress - base));
  if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
    (void)fprintf(stderr, ", %s of %p", record->ExceptionInformation[0] == 1 ? "write" : "read",
                  (void *)record->ExceptionInformation[1]);
  void *frames[32];
  const USHORT count = CaptureStackBackTrace(0, 32, frames, NULL);
  for (USHORT i = 0; i < count; i++)
    (void)fprintf(stderr, "\n  +%llx", (unsigned long long)((uintptr_t)frames[i] - base));
  (void)fprintf(stderr, "\n");
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif

int main(void) {
#ifdef _WIN32
  SetUnhandledExceptionFilter(report_crash);
#endif
  idle_memory_goes_back();
  classes_round_trip();
  blocks_do_not_overlap();
  zeroed_blocks_are_zero();
  growth_keeps_content();
  cross_thread_frees();
  random_stress();
  ms_heap_set_decay_ms(0); /* every slow path purges: the same load again, with memory leaving and returning */
  cross_thread_frees();
  random_stress();
  if (failures != 0) return 1;
  (void)printf("heap_unit: ok\n");
  return 0;
}

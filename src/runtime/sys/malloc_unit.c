/* Unit test of the C library allocator on the runtime heap (malloc_override.c, malloc_zone_macos.c): the libc names
 * reach the heap, contents survive resizes, threads free each other's blocks, fork keeps a working allocator in the
 * child, and pointers the heap did not make are left to their maker. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <malloc.h>
#define strdup _strdup
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "base/heap_os.h"
#include "runtime/sys/malloc.h"
#include "runtime/sys/sys.h"

static _Atomic int failures;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      atomic_fetch_add(&failures, 1);                                       \
    }                                                                       \
  } while (0)

static void fill(uint8_t *block, size_t size, uint8_t seed) {
  for (size_t i = 0; i < size; i++) block[i] = (uint8_t)(seed + i * 31);
}
static int holds(const uint8_t *block, size_t size, uint8_t seed) {
  for (size_t i = 0; i < size; i++)
    if (block[i] != (uint8_t)(seed + i * 31)) return 0;
  return 1;
}

static void names_reach_the_heap(void) {
  void *a = malloc(40);
  void *b = calloc(1000, 8);
  CHECK(a != NULL && ms_heap_owns(a));
  CHECK(b != NULL && ms_heap_owns(b));
  for (size_t i = 0; i < 8000; i++) CHECK(((uint8_t *)b)[i] == 0);
  free(a);
  free(b);
  free(NULL);
  char *copy = strdup("hello");
#ifdef _WIN32 /* the C runtime DLL makes this block itself: free must hand it back, not take it for ours */
  CHECK(copy != NULL && !ms_heap_owns(copy) && copy[0] == 'h' && copy[4] == 'o' && copy[5] == 0);
#else
  CHECK(copy != NULL && ms_heap_owns(copy) && copy[0] == 'h' && copy[4] == 'o' && copy[5] == 0);
#endif
  free(copy);
}

/* Through pointers, so the compiler cannot fold the calls by its own idea of what malloc does. */
static void *(*volatile call_malloc)(size_t) = malloc;
static void *(*volatile call_calloc)(size_t, size_t) = calloc;
static void *(*volatile call_realloc)(void *, size_t) = realloc;

static void sizes_and_limits(void) {
  errno = 0;
  CHECK(call_calloc((size_t)1 << 62, 8) == NULL && errno == ENOMEM);
  errno = 0;
  CHECK(call_malloc((size_t)1 << 62) == NULL && errno == ENOMEM);
  void *p = malloc(100);
  void *none = call_realloc(p, 0);
#ifdef __linux__
  CHECK(none == NULL); /* freed, as glibc does; other systems may return a small block */
#endif
  free(none);
  void *q = realloc(NULL, 64);
  CHECK(q != NULL);
  free(q);
}

static void resizes_keep_contents(void) {
  const size_t sizes[] = {1,     15,      16,      17,       100,     4096,  65535, 65536,
                          65537, 1 << 20, 5 << 20, 40 << 20, 3 << 20, 70000, 20,    1};
  uint8_t *block = malloc(1);
  size_t size = 1;
  fill(block, size, 9);
  for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
    block = realloc(block, sizes[i]);
    CHECK(block != NULL);
    if (block == NULL) return;
    const size_t kept = size < sizes[i] ? size : sizes[i];
    CHECK(holds(block, kept, 9));
    size = sizes[i];
    fill(block, size, 9);
  }
  free(block);
}

#ifdef _WIN32
static void alignments(void) {
} /* _aligned_malloc is dllimport in the CRT headers; a reference would pull the DLL's own */
#else
static void alignments(void) {
#if defined(__APPLE__) && defined(__aarch64__)
  const size_t max_align = 16384;
#else
  const size_t max_align = 4096;
#endif
  for (size_t alignment = 16; alignment <= max_align; alignment <<= 1) {
    for (size_t size = 1; size < 70000; size = size * 3 + 1) {
      void *block = NULL;
      CHECK(posix_memalign(&block, alignment, size) == 0);
      CHECK(block != NULL && ((uintptr_t)block & (alignment - 1)) == 0);
      memset(block, 0xAB, size);
      free(block);
    }
  }
  void *block = NULL;
  CHECK(posix_memalign(&block, max_align * 2, 10) != 0);
  CHECK(posix_memalign(&block, 24, 10) == EINVAL);
}
#endif

enum { THREADS = 8, ROUNDS = 40000, SLOTS = 64 };
static _Atomic(uint8_t *) mailbox[THREADS][SLOTS];

/* Each thread allocates, fills and posts blocks, takes blocks other threads posted, verifies and frees them. */
static void hammer(void *arg) {
  const unsigned me = (unsigned)(uintptr_t)arg;
  unsigned seed = me * 2654435761u + 1;
  for (int round = 0; round < ROUNDS; round++) {
    seed = seed * 1664525u + 1013904223u;
    const size_t size = (seed >> 8) % 7 == 0 ? (seed >> 4) % 300000 + 1 : (seed >> 4) % 700 + 1;
    uint8_t *block = malloc(size + 1);
    CHECK(block != NULL);
    if (block == NULL) continue;
    block[0] = (uint8_t)(size);
    fill(block + 1, size, block[0]);
    const unsigned target = (seed >> 20) % THREADS, slot = (seed >> 12) % SLOTS;
    uint8_t *old = atomic_exchange(&mailbox[target][slot], block);
    if (old != NULL) {
      CHECK(ms_heap_owns(old));
      free(old);
    }
    uint8_t *mine = atomic_exchange(&mailbox[me][(seed >> 3) % SLOTS], NULL);
    if (mine != NULL) {
      mine = realloc(mine, (seed >> 9) % 5000 + 2);
      CHECK(mine != NULL);
      free(mine);
    }
  }
}

static void threads_free_each_others_blocks(void) {
  MsSysThread *threads[THREADS];
  for (uintptr_t i = 0; i < THREADS; i++) {
    threads[i] = ms_sys_thread_spawn(0, hammer, (void *)i);
    CHECK(threads[i] != NULL);
  }
  for (int i = 0; i < THREADS; i++)
    if (threads[i] != NULL) ms_sys_thread_join(threads[i]);
  for (int t = 0; t < THREADS; t++)
    for (int s = 0; s < SLOTS; s++) free(atomic_exchange(&mailbox[t][s], NULL));
}

#ifdef _WIN32
static void fork_while_threads_allocate(void) {} /* no fork on Windows */
#else
static void busy(void *arg) {
  _Atomic int *stop = arg;
  while (!atomic_load(stop)) {
    void *a = malloc(100), *b = malloc(200000);
    free(a);
    free(b);
  }
}

/* A child forked while other threads allocate must still allocate (no heap lock held by a thread that is gone). */
static void fork_while_threads_allocate(void) {
  _Atomic int stop = 0;
  MsSysThread *threads[4];
  for (int i = 0; i < 4; i++) {
    threads[i] = ms_sys_thread_spawn(0, busy, &stop);
    CHECK(threads[i] != NULL);
  }
  for (int round = 0; round < 60; round++) {
    const pid_t child = fork();
    if (child == 0) {
      void *a = malloc(100), *b = malloc(300000);
      free(a);
      free(b);
      _exit(0);
    }
    int status = 0;
    CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }
  atomic_store(&stop, 1);
  for (int i = 0; i < 4; i++)
    if (threads[i] != NULL) ms_sys_thread_join(threads[i]);
}
#endif

static void foreign_pointers_are_not_ours(void) {
  int on_stack = 0;
  static int in_data;
  CHECK(!ms_heap_owns(&on_stack));
  CHECK(!ms_heap_owns(&in_data));
  CHECK(!ms_heap_owns((void *)1));
  void *mapped = malloc(10);
  CHECK(ms_heap_owns(mapped));
  free(mapped);
}

int main(void) {
  ms_malloc_install();
  names_reach_the_heap();
  sizes_and_limits();
  resizes_keep_contents();
  alignments();
  threads_free_each_others_blocks();
  fork_while_threads_allocate();
  foreign_pointers_are_not_ours();
  if (failures != 0) return 1;
  (void)puts("ok");
  return 0;
}

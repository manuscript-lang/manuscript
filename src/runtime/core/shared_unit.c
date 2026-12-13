/* Unit test of the atomic count behind Shared[T] (shared.c): single-thread retain/release, exact cross-thread
 * uniqueness and immediate drop after move, shell free for take(), NULL release, and multi-thread stress. */
#include <stdatomic.h>
#include <stdio.h>

#include "base/alloc.h"
#include "base/desc.h"
#include "runtime/sys/sys.h"

uint8_t *msrt_shared_new(uint8_t *value, const MsTypeDesc *desc);
void msrt_shared_retain(uint8_t *value);
void msrt_shared_release(uint8_t *value);
uint8_t msrt_shared_unique(uint8_t *value);
void msrt_shared_free_shell(uint8_t *value);

static int failures = 0;

#define CHECK(condition)                                                    \
  do {                                                                      \
    if (!(condition)) {                                                     \
      (void)fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
      failures++;                                                           \
    }                                                                       \
  } while (0)

static _Atomic int drops;
static void count_drop(uint8_t *slot) {
  (void)slot;
  atomic_fetch_add(&drops, 1);
}
static const MsTypeDesc counted = {.size = 8, .align = 8, .kind = MS_KIND_CUSTOM, .drop = count_drop};

static uint8_t *make(void) {
  int64_t value = 7;
  return msrt_shared_new((uint8_t *)&value, &counted);
}

static void on_other_thread(MsSysThreadFn step, uint8_t *value) {
  MsSysThread *const thread = ms_sys_thread_spawn(0, step, value);
  ms_sys_thread_join(thread);
}

/* Verifies a value moved to another thread is immediately unique and drops immediately there. */
static void check_unique_and_drop_there(void *value) {
  CHECK(msrt_shared_unique(value) == 1);
  msrt_shared_release(value);
}

/* Verifies a value moved to another thread can take() / free_shell() in O(1) without dropping. */
static void check_unique_and_take_there(void *value) {
  CHECK(msrt_shared_unique(value) == 1);
  msrt_shared_free_shell(value);
}

static void stress_worker(void *value) {
  for (int i = 0; i < 50000; i++) {
    msrt_shared_retain(value);
    msrt_shared_release(value);
  }
  msrt_shared_release(value);
}

int main(void) {
  ms_alloc_track_live();
  const int64_t before = ms_alloc_live_bytes();

  /* Releasing NULL (e.g. a moved-out shell after take()) is a safe no-op. */
  msrt_shared_release(NULL);

  /* Single-thread retain/release/unique (non-atomic fast path before any second thread exists). */
  CHECK(!ms_sys_is_multithreaded());
  uint8_t *value = make();
  CHECK(msrt_shared_unique(value) == 1);
  msrt_shared_retain(value);
  CHECK(msrt_shared_unique(value) == 0);
  msrt_shared_release(value);
  CHECK(msrt_shared_unique(value) == 1);
  msrt_shared_release(value);
  CHECK(drops == 1);

  /* Created single-threaded, then moved to another thread: monotonic transition to atomic + immediate drop. */
  value = make();
  on_other_thread(check_unique_and_drop_there, value);
  CHECK(ms_sys_is_multithreaded());
  CHECK(drops == 2);

  /* Moved to another thread: exact uniqueness and O(1) take() shell free without dropping payload. */
  value = make();
  on_other_thread(check_unique_and_take_there, value);
  CHECK(drops == 2);

  /* Concurrent retain/release across 8 threads. */
  value = make();
  MsSysThread *threads[8];
  for (int i = 0; i < 8; i++) {
    msrt_shared_retain(value);
    threads[i] = ms_sys_thread_spawn(0, stress_worker, value);
  }
  msrt_shared_release(value);
  for (int i = 0; i < 8; i++) ms_sys_thread_join(threads[i]);
  CHECK(drops == 3);

  CHECK(ms_alloc_live_bytes() == before);
  if (failures == 0) (void)printf("shared_unit: ok\n");
  return failures == 0 ? 0 : 1;
}

/* shared.c: reference count behind `Shared[T]` (src/stdlib/shared.ms).
 *
 * A shared value lives in one block: a 16-byte head (type descriptor + count), then the value.
 * While the process is single-threaded (`!ms_sys_is_multithreaded()`), retain/release/unique use plain relaxed
 * loads and stores with zero atomic RMW instructions. Once any second thread is spawned, all threads switch
 * monotonically to atomic counting (with an acquire-load == 1 fast path on unique drops), keeping `is_unique()`,
 * copy-on-write `edit()`, and O(1) `take()` exact on every thread with immediate drops and zero isolate mail.
 * Deep chains drop iteratively through `msrt_drop_enter`. */
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "base/alloc.h"
#include "base/desc.h"
#include "runtime/core/alloc.h"
#include "runtime/sys/sys.h"

typedef struct ShHead {
  const MsTypeDesc *desc;
  _Atomic int64_t count;
} ShHead;

_Static_assert(sizeof(ShHead) == 16, "the value starts 16-byte aligned right after the head");

static ShHead *head_of(uint8_t *value) { return (ShHead *)(void *)(value - sizeof(ShHead)); }
static uint8_t *value_of(ShHead *head) { return (uint8_t *)(head + 1); }

static void drop_value(uint8_t *block) {
  ShHead *const head = (ShHead *)(void *)block;
  ms_slot_drop(head->desc, value_of(head));
}

/* Drops the value and frees the block. A long chain of shared values drops through the runtime's bounded drop
 * queue, so its depth never reaches the stack. */
static void destroy(ShHead *head) {
  if (msrt_drop_enter() != 0) {
    msrt_drop_defer(drop_value, (uint8_t *)head);
    return;
  }
  drop_value((uint8_t *)head);
  ms_free(head);
  msrt_drop_leave();
}

uint8_t *msrt_shared_alloc(const MsTypeDesc *desc) {
  ShHead *const head = ms_alloc_zeroed(sizeof(ShHead) + desc->size);
  head->desc = desc;
  atomic_init(&head->count, 1);
  return value_of(head);
}

uint8_t *msrt_shared_new(uint8_t *value, const MsTypeDesc *desc) {
  ShHead *const head = ms_alloc(sizeof(ShHead) + desc->size);
  head->desc = desc;
  atomic_init(&head->count, 1);
  memcpy(value_of(head), value, desc->size);
  return value_of(head);
}

void msrt_shared_retain(uint8_t *value) {
  ShHead *const head = head_of(value);
  if (!ms_sys_is_multithreaded()) {
    const int64_t n = atomic_load_explicit(&head->count, memory_order_relaxed);
    atomic_store_explicit(&head->count, n + 1, memory_order_relaxed);
    return;
  }
  atomic_fetch_add_explicit(&head->count, 1, memory_order_relaxed);
}

void msrt_shared_release(uint8_t *value) {
  if (value == NULL) return;
  ShHead *const head = head_of(value);
  if (!ms_sys_is_multithreaded()) {
    const int64_t n = atomic_load_explicit(&head->count, memory_order_relaxed);
    if (n == 1)
      destroy(head);
    else
      atomic_store_explicit(&head->count, n - 1, memory_order_relaxed);
    return;
  }
  if (atomic_load_explicit(&head->count, memory_order_acquire) == 1) {
    destroy(head);
    return;
  }
  if (atomic_fetch_sub_explicit(&head->count, 1, memory_order_acq_rel) == 1) destroy(head);
}

/* 1 when this is the only reference on any thread, so `edit()` mutates in place and `take()` moves out in O(1). */
uint8_t msrt_shared_unique(uint8_t *value) {
  ShHead *const head = head_of(value);
  if (!ms_sys_is_multithreaded()) return atomic_load_explicit(&head->count, memory_order_relaxed) == 1;
  return atomic_load_explicit(&head->count, memory_order_acquire) == 1;
}

/* Frees the block shell after `take()` has moved the value out, without dropping the value. */
void msrt_shared_free_shell(uint8_t *value) { ms_free(head_of(value)); }

/* Shields, cancellation and guards of the running task. See unwind.h. */
#include "runtime/core/unwind.h"

#include "runtime/core/scheduler.h"

static inline MsUnwind *unwind_running(void) { return &ms_task_running()->unwind; }

void ms_unwind_refresh_cancel(MsUnwind *u) {
  uint8_t flag = 0;
  if (atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) == 0) {
    const uint8_t stop = ms_sched_stop_request();
    flag = stop > u->task_cancel ? stop : u->task_cancel;
  }
  atomic_store_explicit(&u->hdr.cancel, flag, memory_order_relaxed);
}

void ms_cancel_set_task(uint8_t value) {
  MsUnwind *const u = unwind_running();
  u->task_cancel = value;
  ms_unwind_refresh_cancel(u);
}
uint8_t ms_cancel_flag(void) {
  MsUnwind *const u = unwind_running();
  if (atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) != 0) return 0;
  return atomic_load_explicit(&u->hdr.cancel, memory_order_relaxed);
}

void ms_shield_enter(void) {
  MsUnwind *const u = unwind_running();
  const uint32_t d = atomic_load_explicit(&u->hdr.shield, memory_order_relaxed);
  if (d == 0)
    atomic_store(&u->hdr.shield, 1); /* seq_cst: matches stop handler ordering */
  else
    atomic_store_explicit(&u->hdr.shield, d + 1, memory_order_relaxed);
  if (d == u->shield_base && ms_unwinding_take()) u->held_unwinding = true;
  atomic_store_explicit(&u->hdr.cancel, 0, memory_order_relaxed);
}

void ms_shield_exit(void) {
  MsUnwind *const u = unwind_running();
  const uint32_t d = atomic_load_explicit(&u->hdr.shield, memory_order_relaxed);
  if (d > 0) {
    if (d - 1 == 0)
      atomic_store(&u->hdr.shield, 0); /* seq_cst: matches stop handler ordering */
    else
      atomic_store_explicit(&u->hdr.shield, d - 1, memory_order_relaxed);
  }
  ms_unwind_refresh_cancel(u);
  if (u->held_unwinding && atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) == u->shield_base) {
    u->held_unwinding = false;
    ms_cancel_deliver();
  }
}

bool ms_shielded(void) { return atomic_load_explicit(&unwind_running()->hdr.shield, memory_order_relaxed) > 0; }

void ms_cancel_deliver(void) {
  MsUnwind *const u = unwind_running();
  if (atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) > u->shield_base) {
    u->held_unwinding = true;
    return;
  }
  atomic_store_explicit(&u->hdr.unwinding, 1, memory_order_relaxed);
}

MS_ALWAYS_INLINE bool ms_unwinding_take(void) {
  MsTaskHdr *const hdr = &unwind_running()->hdr;
  if (atomic_load_explicit(&hdr->unwinding, memory_order_relaxed) == 0) return false;
  atomic_store_explicit(&hdr->unwinding, 0, memory_order_relaxed);
  return true;
}

bool ms_unwinding(void) { return atomic_load_explicit(&unwind_running()->hdr.unwinding, memory_order_relaxed) != 0; }
MS_ALWAYS_INLINE uint64_t ms_started_next(void) { return ++unwind_running()->started; }

MS_ALWAYS_INLINE MsGuardStatus ms_guard_call(void (*code)(void *), void *data, MsFaultText *message) {
  MsUnwind *const u = unwind_running();
  if (message != NULL) *message = (MsFaultText){0};
  const uint32_t saved_base = u->shield_base;
  const MsFaultText saved_pending = u->pending;
  const bool saved_held = u->held_unwinding;
  u->shield_base = atomic_load_explicit(&u->hdr.shield, memory_order_relaxed);
  u->pending = (MsFaultText){0};
  u->held_unwinding = false;
  const uint64_t mark = u->started;
  code(data);
  if (!ms_unwinding_take()) {
    u->shield_base = saved_base;
    u->pending = saved_pending;
    u->held_unwinding = saved_held;
    return MS_GUARD_OK;
  }
  promise_end_started(mark);
  const MsFaultText inner = u->pending;
  u->shield_base = saved_base;
  u->pending = saved_pending;
  u->held_unwinding = saved_held;
  if (inner.detail == NULL) return MS_GUARD_CANCELLED;
  if (message != NULL)
    *message = inner;
  else {
    MsFaultText drop = inner;
    ms_fault_text_release(&drop);
  }
  return MS_GUARD_FAULT;
}

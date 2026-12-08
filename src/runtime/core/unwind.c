/* Shields, cancellation and guards of the running task. See unwind.h. */
#include "runtime/core/unwind.h"

#include "runtime/core/scheduler.h"

static inline MsUnwind *unwind_running(void) { return &ms_task_running()->unwind; }

static void unwind_refresh_flag(MsUnwind *u) {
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
  unwind_refresh_flag(u);
}

uint8_t ms_cancel_flag(void) { return atomic_load_explicit(&unwind_running()->hdr.cancel, memory_order_relaxed); }

void ms_shield_enter(void) {
  MsUnwind *const u = unwind_running();
  const uint32_t d = atomic_load_explicit(&u->hdr.shield, memory_order_relaxed);
  atomic_store_explicit(&u->hdr.shield, d + 1, memory_order_relaxed);
  if (d == 0 && ms_unwinding_take()) {
    u->held_unwinding = true;
  }
  atomic_store_explicit(&u->hdr.cancel, 0, memory_order_relaxed);
}

void ms_shield_exit(void) {
  MsUnwind *const u = unwind_running();
  const uint32_t d = atomic_load_explicit(&u->hdr.shield, memory_order_relaxed);
  if (d > 0) {
    if (d - 1 == 0) {
      atomic_store(&u->hdr.shield, 0); /* seq_cst: matches stop handler ordering */
    } else {
      atomic_store_explicit(&u->hdr.shield, d - 1, memory_order_relaxed);
    }
  }
  unwind_refresh_flag(u);
  if (u->held_unwinding && atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) == 0) {
    u->held_unwinding = false;
    ms_cancel_deliver();
  }
}

bool ms_shielded(void) { return atomic_load_explicit(&unwind_running()->hdr.shield, memory_order_relaxed) > 0; }

void ms_cancel_deliver(void) {
  MsUnwind *const u = unwind_running();
  if (atomic_load_explicit(&u->hdr.shield, memory_order_relaxed) > 0) {
    u->held_unwinding = true;
    return;
  }
  atomic_store_explicit(&u->hdr.unwinding, 1, memory_order_relaxed);
}

MS_ALWAYS_INLINE bool ms_unwinding_take(void) {
  MsTaskHdr *const hdr = &unwind_running()->hdr;
  if (atomic_load_explicit(&hdr->unwinding, memory_order_relaxed) == 0) {
    return false;
  }
  atomic_store_explicit(&hdr->unwinding, 0, memory_order_relaxed);
  return true;
}

bool ms_unwinding(void) { return atomic_load_explicit(&unwind_running()->hdr.unwinding, memory_order_relaxed) != 0; }
MS_ALWAYS_INLINE uint64_t ms_started_next(void) { return ++unwind_running()->started; }

MS_ALWAYS_INLINE MsGuardStatus ms_guard_call(void (*code)(void *), void *data, MsFaultText *message) {
  MsUnwind *const u = unwind_running();
  if (message != NULL) {
    *message = (MsFaultText){0};
  }
  const uint64_t mark = u->started;
  code(data);
  if (!ms_unwinding_take()) {
    return MS_GUARD_OK;
  }
  u->held_unwinding = false;
  const MsSched *const sched = ms_sched();
  if (sched->hooks.end_started != NULL) {
    sched->hooks.end_started(mark);
  }
  if (u->pending.detail == NULL) {
    return MS_GUARD_CANCELLED;
  }
  if (message != NULL) {
    *message = u->pending;
  } else {
    ms_fault_text_release(&u->pending);
  }
  u->pending = (MsFaultText){0};
  return MS_GUARD_FAULT;
}

/* unwind.h: per-task unwind header (ABI), cancellation shields, and guarded calls. */
#ifndef MS_RUNTIME_CORE_UNWIND_H
#define MS_RUNTIME_CORE_UNWIND_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/layout.h"
#include "base/safe.h"
#include "runtime/core/fault.h"

typedef struct MsTaskHdr {
  uintptr_t limit;
  _Atomic uint8_t cancel;
  uint8_t reserved;
  uint16_t reserved_stop_shield;
  _Atomic uint32_t shield;
  _Atomic uint8_t unwinding;
} MsTaskHdr;

_Static_assert(offsetof(MsTaskHdr, cancel) == 8, "ISOLATE_HDR_CANCEL");
_Static_assert(offsetof(MsTaskHdr, unwinding) == MS_HDR_UNWINDING, "ISOLATE_HDR_UNWINDING");

typedef struct MsUnwind {
  MsTaskHdr hdr;
  uint64_t started;
  uintptr_t stack_low, stack_high, stack_chain;
  uint32_t shield_base;
  uint8_t task_cancel;
  MsFaultText pending;
  bool reporting, held_unwinding;
  uint64_t shield_saved_unwinding;
  uint32_t shield_saved_overflow;
} MsUnwind;

void ms_shield_enter(void);
void ms_shield_exit(void);
bool ms_shielded(void);
void ms_cancel_set_task(uint8_t value);
void ms_unwind_refresh_cancel(MsUnwind *u) MS_NONNULL;
uint8_t ms_cancel_flag(void);
void ms_cancel_deliver(void);
void ms_fault_deliver(void);
bool ms_unwinding_take(void);
bool ms_unwinding(void);
uint64_t ms_started_next(void);
MsGuardStatus ms_guard_call(void (*code)(void *), void *data, MsFaultText *message) MS_NONNULL_ARGS(1);

#endif

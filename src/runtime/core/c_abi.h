#ifndef MS_RUNTIME_CORE_C_ABI_H
#define MS_RUNTIME_CORE_C_ABI_H

#include <stdint.h>

int32_t msrt_c_errno(void);
uint32_t msrt_c_last_error(void);
/* The first thing a `c_fn` entry does: a callback C runs on a thread the runtime does not own (one a C library
 * started) cannot touch scheduler state, so the process faults. A thread the runtime runs Manuscript on has a
 * scheduler from its start, so a stored callback C calls later, from any `extern` call on that thread, passes. */
void msrt_c_callback_enter(void);

#endif

/* The task calls generated code and the natives make by exported name, over the scheduler in task.h.
 * Each turns a failure status into a fault with the message programs have always seen. */
#ifndef MS_RUNTIME_CORE_TASK_ABI_H
#define MS_RUNTIME_CORE_TASK_ABI_H

#include <stdint.h>

/* ms-sig: msrt_task_read_limit(timeout_ns: i64) -> i64 @domain=task */
int64_t msrt_task_read_limit(int64_t timeout_ns);
/* ms-sig: msrt_task_read_whole(on: i64) -> i64 @domain=task */
int64_t msrt_task_read_whole(int64_t on);
/* ms-sig: msrt_task_read_limit_restore(previous: i64) @domain=task */
void msrt_task_read_limit_restore(int64_t previous);
/* ms-sig: msrt_task_grow(shim: unsafe extern "C-unwind" fn(*mut u8), block: *mut u8) */
void msrt_task_grow(void (*shim)(void *), void *block);

#endif

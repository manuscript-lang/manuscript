/* The task ABI. See task_abi.h. */
#include "runtime/core/task_abi.h"

#include "runtime/core/fault.h"
#include "runtime/core/task.h"

static const char depth_message[] =
    "stack overflow: call depth limit exceeded (recursion too deep or stack frames too large); check the "
    "recursion for a missing base case, or iterate instead";

int64_t msrt_task_read_limit(int64_t timeout_ns) { return ms_task_read_limit(timeout_ns); }

int64_t msrt_task_read_whole(int64_t on) { return ms_task_read_whole(on != 0) ? 1 : 0; }

void msrt_task_read_limit_restore(int64_t previous) { ms_task_read_limit_restore(previous); }

void msrt_task_grow(void (*shim)(void *), void *block) {
  if (ms_task_grow(shim, block) != MS_TASK_OK) {
    ms_fault_text(MS_FAULT_KIND_STACK_OVERFLOW, depth_message);
  }
}

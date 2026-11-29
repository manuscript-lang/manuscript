/* The C runtime's allocator on Windows, for blocks the size classes do not serve. */
#include "runtime/sys/sys.h"

extern void *realloc(void *ptr, size_t size);

void *ms_sys_realloc(void *ptr, size_t size) { return realloc(ptr, size); }

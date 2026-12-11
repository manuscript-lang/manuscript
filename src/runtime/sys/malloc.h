/* runtime/sys/malloc.h: the C library's allocator on the runtime heap (malloc_override.c, malloc_zone_macos.c). */
#ifndef MS_RUNTIME_SYS_MALLOC_H
#define MS_RUNTIME_SYS_MALLOC_H

/* Makes the heap the process's allocator where defining the names is not enough (macOS: registers the malloc zone;
 * Linux: the fork handlers). Called once, first thing in the process, before any thread starts. */
void ms_malloc_install(void);

#endif

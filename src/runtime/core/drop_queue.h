/* runtime/core/drop_queue.h: bounded-stack drop and copy of recursive data (drop_queue.c). */
#ifndef MS_RUNTIME_CORE_DROP_QUEUE_H
#define MS_RUNTIME_CORE_DROP_QUEUE_H

#include <stddef.h>
#include <stdint.h>

int64_t msrt_drop_enter(void);
void msrt_drop_defer(void (*run)(uint8_t *block), uint8_t *block);
void msrt_drop_leave(void);
void msrt_slot_copy_grown(void (*copy)(const uint8_t *src, uint8_t *dst), const uint8_t *src, uint8_t *dst);

/* Frees this thread's worklist when its scheduler ends. */
void ms_drop_queue_release(void);

#endif

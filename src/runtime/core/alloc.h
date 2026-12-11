/* runtime/core/alloc.h: heap stats, stats-variant counters, bounded MsObj/deep drop, scratch slot, release hooks, C ABI. */
#ifndef MS_CORE_ALLOC_H
#define MS_CORE_ALLOC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/alloc.h"
#include "base/desc.h"

void ms_core_heap_stats(int64_t *used, int64_t *committed);
void ms_core_heap_report(void);
void *msrt_alloc(size_t size);
void *msrt_realloc(void *block, size_t size);
void msrt_free(void *block);
void msrt_ops_add(int64_t count);

#ifdef MS_STATS
bool ms_stats_park(void);
void ms_stats_park_internal(bool on);
uint64_t ms_stats_parks(void);
void ms_stats_copy(int kind, size_t bytes);
void ms_stats_copies(uint64_t out[4]);
#else
static inline bool ms_stats_park(void) { return false; }
static inline void ms_stats_park_internal(bool on) { (void)on; }
static inline void ms_stats_copy(int kind, size_t bytes) {
  (void)kind;
  (void)bytes;
}
#endif

MsObj *msrt_obj_clone(MsObj *object);
void msrt_obj_drop(MsObj *object);
void ms_obj_install_bounded_drop(void);
MsObj *msrt_refbox_new(void *ptr, void (*on_drop)(void *ptr, void *cache));
void *msrt_refbox_ptr(const void *object);
/* A one-slot cache of a scratch value beside the box: take empties it, put fills it (0 when it was already full). */
void *msrt_refbox_take_cache(const void *object);
uint8_t msrt_refbox_put_cache(const void *object, void *value);

int64_t msrt_drop_enter(void);
void msrt_drop_defer(void (*run)(uint8_t *block), uint8_t *block);
void msrt_drop_leave(void);
void msrt_slot_copy_grown(void (*copy)(const uint8_t *src, uint8_t *dst), const uint8_t *src, uint8_t *dst);
void ms_drop_queue_release(void);

typedef void (*MsReleaseFn)(void);
void ms_release_at_exit(MsReleaseFn release);
void ms_release_run(void);
void ms_quiesce_at_thread_exit(MsReleaseFn quiesce);
void ms_quiesce_run(void);

int32_t msrt_c_errno(void);
uint32_t msrt_c_last_error(void);
void msrt_c_callback_enter(void);

typedef struct MsrtScratch {
  _Alignas(16) uint64_t words[8];
  uint8_t *ptr;
  bool heap;
} MsrtScratch;

static inline void msrt_scratch_open(MsrtScratch *s, size_t size) {
  s->heap = size > sizeof s->words;
  s->ptr = s->heap ? ms_alloc(size) : (uint8_t *)s->words;
}
static inline void msrt_scratch_close(const MsrtScratch *s) {
  if (s->heap) ms_free(s->ptr);
}

#endif

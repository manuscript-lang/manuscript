/* The completion ring: how a libuv callback tells the scheduler that a descriptor is ready.
 *
 * A callback never runs scheduler or Manuscript code (a guard jump must not cross a libuv frame). It pushes one
 * MsIoReady, naming the descriptor and its readiness bits, and the scheduler pops the entries after uv_run returns.
 * One ring belongs to each scheduler thread's loop, so it needs no lock.
 *
 * The ring cannot grow inside a callback, so its capacity is fixed when the loop opens.
 */
#ifndef MS_RUNTIME_IO_RING_H
#define MS_RUNTIME_IO_RING_H

#include "base/safe.h"

/* A descriptor that became ready. The layout equals MsPollReady (core/task.h). */
typedef struct MsIoReady {
  uintptr_t fd;
  uint32_t bits;
} MsIoReady;

typedef struct MsIoRing MsIoRing;

/* A ring for at least `capacity` entries (rounded up to a power of two), owned by the caller. */
MS_RETURNS_NONNULL MsIoRing *ms_io_ring_new(uint32_t capacity);
void ms_io_ring_free(MsIoRing *ring);

/* Appends `ready`. False when the ring is full. */
MS_NONNULL bool ms_io_ring_push(MsIoRing *ring, MsIoReady ready);
/* Removes the oldest entry into `*ready`. False when the ring is empty and `*ready` is untouched. */
MS_NODISCARD MS_NONNULL bool ms_io_ring_pop(MsIoRing *ring, MsIoReady *ready);
MS_NONNULL uint32_t ms_io_ring_length(const MsIoRing *ring);
/* How many entries the ring holds when full. */
MS_NONNULL uint32_t ms_io_ring_capacity(const MsIoRing *ring);

#endif

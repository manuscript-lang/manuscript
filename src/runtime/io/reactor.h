/* The reactor: descriptor readiness and blocking work on libuv, one loop per scheduler thread.
 *
 * libuv callbacks only record events in a ring (ring.h); no scheduler or Manuscript code runs inside libuv, so a
 * jump out of a task never crosses a libuv frame. The reactor is the readiness backend the scheduler's MsPollOps
 * (core/task.h) are built on.
 *
 * Every function other than ms_io_wake and ms_io_kick belongs to the scheduler thread that opened its reactor.
 */
#ifndef MS_RUNTIME_IO_REACTOR_H
#define MS_RUNTIME_IO_REACTOR_H

#include "base/safe.h"
#include "runtime/io/ring.h"

/* Interest and readiness bits; they equal the MS_WAIT_* constants of the scheduler. */
enum {
  MS_IO_BIT_READ = 1,
  MS_IO_BIT_WRITE = 2,
  MS_IO_BIT_HUP = 4,
  /* Interest only: keep the descriptor's handle after the event instead of closing it on unwatch. */
  MS_IO_BIT_KEEP = 32,
  /* Interest only: the caller's system call just reported nothing more to take; report the next edge (edge.h). */
  MS_IO_BIT_EDGE = 256,
};

/* A descriptor that became ready. The layout equals MsPollReady (core/task.h). */
typedef struct MsIoReady {
  uintptr_t fd;
  uint32_t bits;
} MsIoReady;

/* What watching a descriptor came to. */
typedef enum MsIoWatch {
  MS_IO_WATCH_ARMED = 0,
  MS_IO_WATCH_ALWAYS = 1, /* cannot be polled (a regular file): ready at once */
  MS_IO_WATCH_FAILED = -1,
} MsIoWatch;

/* One thread's loop. Opaque; MsIoReactor pointers cross to other threads only for ms_io_wake. */
typedef struct MsIoReactor MsIoReactor;

/* Opens the calling thread's reactor. On success *reactor is the new reactor, owned by the calling thread until
 * ms_io_close. */
MS_NODISCARD MS_NONNULL bool ms_io_open(MsIoReactor **reactor);

/* Closes the calling thread's reactor and every descriptor handle it holds. */
void ms_io_close(void);

/* Interrupts the wait of `reactor`; safe from any thread and from a signal handler. The caller guarantees the
 * reactor is not closed meanwhile. */
MS_NONNULL void ms_io_wake(MsIoReactor *reactor);

/* Watches `fd` once for the MS_IO_BIT_READ and MS_IO_BIT_WRITE bits of `events` (neither: reads), reporting it at
 * once if it is already ready. MS_IO_BIT_KEEP keeps the descriptor's handle across waits until ms_io_forget. */
MsIoWatch ms_io_watch(int fd, uint32_t events);

/* Whether the calling thread's reactor registers descriptors edge-triggered (MS_IO_BIT_EDGE). */
bool ms_io_edge_supported(void);

/* Registers `fd` for `cookie` (a number that names this connection among the ones that ever had the descriptor
 * number) and clears the bits in `bits` of what edges reported. Call it before the system call whose "nothing more"
 * ends in a wait with MS_IO_BIT_EDGE. False when edges cannot be used for the descriptor. */
bool ms_io_edge_reset(int fd, uint64_t cookie, uint32_t bits);

/* Whether `fd` is not yet registered for `cookie` on this thread or an edge for `bits` arrived since ms_io_edge_reset. */
bool ms_io_edge_ready(int fd, uint64_t cookie, uint32_t bits);
/* Ends the edge registration of `fd` on this thread only if it still belongs to `cookie`. */
void ms_io_edge_forget(int fd, uint64_t cookie);

/* Stops watching `fd`. */
void ms_io_unwatch(int fd);

/* Ends the kept handle of `fd`; call it before the owner closes the descriptor. */
void ms_io_forget(int fd);

/* Waits up to `timeout_ns` (0 does not block, negative waits for an event) and writes the descriptors that became
 * ready to out[0..capacity). *count is how many. False when the calling thread has no reactor. A wake-up ends the
 * wait with *count possibly 0, so the caller looks for work again. */
MS_NODISCARD MS_NONNULL bool ms_io_wait(int64_t timeout_ns, MsIoReady *out, size_t capacity, size_t *count);

/* Windows: watching waitable kernel objects (a child process). A task waiting on one for reading wakes once it is
 * signalled. Elsewhere they report false and do nothing. */
MS_NODISCARD bool ms_io_object_watch(uintptr_t handle);
void ms_io_object_drop(uintptr_t handle);

#endif

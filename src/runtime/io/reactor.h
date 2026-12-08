/* The reactor: descriptor readiness and blocking work on libuv, one loop per scheduler thread.
 * libuv callbacks only record events in a ring; no scheduler or Manuscript code runs inside libuv.
 * Every function other than ms_io_wake belongs to the scheduler thread that opened its reactor. */
#ifndef MS_RUNTIME_IO_REACTOR_H
#define MS_RUNTIME_IO_REACTOR_H

#include "base/safe.h"

enum {
  MS_IO_BIT_READ = 1,
  MS_IO_BIT_WRITE = 2,
  MS_IO_BIT_HUP = 4,
  MS_IO_BIT_EDGE = 256,
};

typedef enum MsIoWatch {
  MS_IO_WATCH_ARMED = 0,
  MS_IO_WATCH_ALWAYS = 1,
  MS_IO_WATCH_FAILED = -1,
} MsIoWatch;

/* Layout matches MsPollReady (core/task.h). */
typedef struct MsIoReady {
  uintptr_t fd;
  uint32_t bits;
} MsIoReady;

typedef struct MsIoReactor MsIoReactor;

MS_NODISCARD MS_NONNULL bool ms_io_open(MsIoReactor **reactor);
void ms_io_close(void);
MS_NONNULL void ms_io_wake(MsIoReactor *reactor);

MsIoWatch ms_io_watch(int fd, uint32_t events);
bool ms_io_edge_supported(void);
bool ms_io_edge_reset(int fd, uint64_t cookie, uint32_t bits);
bool ms_io_edge_ready(int fd, uint64_t cookie, uint32_t bits);
void ms_io_edge_forget(int fd, uint64_t cookie);
void ms_io_unwatch(int fd);

MS_NODISCARD MS_NONNULL bool ms_io_wait(int64_t timeout_ns, MsIoReady *out, size_t capacity, size_t *count);

MsIoReactor *ms_io_reactor_current(void);
MS_NONNULL void *ms_io_reactor_loop(MsIoReactor *reactor);

#endif

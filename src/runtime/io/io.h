/* runtime/io/io.h: reactor, blocking thread-pool, stop signals + grace timer, and buffered stdout/captures. */
#ifndef MS_RUNTIME_IO_IO_H
#define MS_RUNTIME_IO_IO_H

#include <stdbool.h>
#include <stdint.h>

#include "base/list.h"
#include "base/safe.h"
#include "base/string.h"

/* ---- blocking pool ---- */
typedef void (*MsPoolJobFn)(void *data);
typedef enum MsPoolWait { MS_POOL_DONE = 0, MS_POOL_TIMED_OUT = 1, MS_POOL_CANCELLED = 2 } MsPoolWait;

MS_NONNULL_ARGS(1, 2) MsPoolWait ms_pool_run(MsPoolJobFn run, MsPoolJobFn release, void *data, int64_t timeout_ns);
MS_NONNULL_ARGS(1) MsPoolWait ms_pool_run_shielded(MsPoolJobFn run, void *data);
MS_NONNULL_ARGS(1) MsPoolWait ms_pool_run_interruptible(MsPoolJobFn run, MsPoolJobFn on_cancel, void *data);
MS_NONNULL bool ms_pool_admit(size_t bytes, bool *cancelled);
void ms_pool_release(void);
bool ms_pool_on_thread(void);

/* ---- reactor ---- */
enum { MS_IO_BIT_READ = 1, MS_IO_BIT_WRITE = 2, MS_IO_BIT_HUP = 4, MS_IO_BIT_EDGE = 256 };
typedef enum MsIoWatch { MS_IO_WATCH_ARMED = 0, MS_IO_WATCH_ALWAYS = 1, MS_IO_WATCH_FAILED = -1 } MsIoWatch;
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

/* ---- shared libuv service loop ---- */
typedef struct MsServiceOp MsServiceOp;
struct MsServiceOp {
  MsServiceOp *next;
  void (*start)(MsServiceOp *op);
  uint64_t token;
  void *sem;
  _Atomic uint32_t references;
  int status;
};

MS_NODISCARD void *ms_service_op_new(size_t size, void (*start)(MsServiceOp *op));
void ms_service_post(MsServiceOp *op);
int ms_service_run_sync(MsServiceOp *op);
void ms_service_op_done(MsServiceOp *op, int status);
void *ms_service_loop(void);
bool ms_service_on_thread(void);

/* ---- stop signals & grace timer ---- */
enum { MS_STOP_INTERRUPT = 2, MS_STOP_TERMINATE = 15 };
typedef void (*MsStopFn)(int signal);
typedef void (*MsStopExpiredFn)(void);

MS_NODISCARD bool ms_io_stop_start(MsStopFn on_stop, MsStopExpiredFn on_expired);
void ms_io_stop_raise(int signal);
void ms_io_stop_arm(uint32_t seconds);
void ms_io_stop_end(void);

/* ---- stdout + test captures ---- */
void ms_stdout_write(MsSpan bytes);
void ms_stdout_flush(void);
void ms_stdout_release(void);
int32_t ms_stdout_error(void);
void msrt_io_write_stderr(const MsString *text);

#endif

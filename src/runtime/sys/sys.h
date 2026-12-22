/* runtime/sys/sys.h: OS abstraction layer (one implementation per OS family: posix, windows). */
#ifndef MS_RUNTIME_SYS_SYS_H
#define MS_RUNTIME_SYS_SYS_H

#include "base/safe.h"

MS_NODISCARD void *ms_sys_map_anon(size_t len);
MS_NODISCARD void *ms_sys_map_region(size_t len);
MS_NODISCARD bool ms_sys_commit(void *p, size_t len);
MS_NODISCARD bool ms_sys_commit_guard(void *p);
void ms_sys_release(void *p, size_t len);
MS_NODISCARD bool ms_sys_guard(void *p, size_t len);
void ms_sys_unmap(void *p, size_t len);

int64_t ms_sys_monotonic_ns(void);

typedef void (*MsSysThreadFn)(void *);
typedef struct MsSysThread MsSysThread;
MS_NODISCARD MsSysThread *ms_sys_thread_spawn(size_t stack, MsSysThreadFn start, void *arg);
MS_NODISCARD MsSysThread *ms_sys_thread_spawn_main(size_t stack, MsSysThreadFn start, void *arg);
bool ms_sys_is_multithreaded(void);
void ms_sys_thread_join(MsSysThread *thread);
uint32_t ms_sys_available_cores(void);

typedef struct MsSysSignal MsSysSignal;
MS_NODISCARD MsSysSignal *ms_sys_signal_new(void);
void ms_sys_signal_free(MsSysSignal *signal);
bool ms_sys_signal_wait(MsSysSignal *signal, int64_t timeout_ns);
void ms_sys_signal_send(MsSysSignal *signal);

typedef struct MsSysMutex MsSysMutex;
MS_NODISCARD MsSysMutex *ms_sys_mutex_new(void);
void ms_sys_mutex_lock(MsSysMutex *mutex);
void ms_sys_mutex_unlock(MsSysMutex *mutex);
void ms_sys_mutex_free(MsSysMutex *mutex);

void ms_sys_yield(void);

MS_NODISCARD bool ms_sys_fd_get_nonblocking(int fd, bool *on);
bool ms_sys_fd_set_nonblocking(int fd, bool on);
bool ms_sys_fd_readable_now(int fd);
MS_NODISCARD bool ms_sys_fd_wait_readable(int fd, int64_t timeout_ns);
MS_NODISCARD bool ms_sys_fd_ready(int fd, bool writes, bool *ready);

typedef struct MsSysFdWait {
  int fd;
  int16_t wants;
  int16_t got;
} MsSysFdWait;
enum { MS_SYS_WAIT_READ = 1, MS_SYS_WAIT_WRITE = 4 };
MS_NODISCARD bool ms_sys_fd_wait_any(MsSysFdWait *entries, size_t count);
MS_NODISCARD bool ms_sys_wake_open(int fds[2]);
void ms_sys_wake_send(int write_fd);
void ms_sys_wake_drain(int read_fd);
void ms_sys_wake_close(const int fds[2]);

typedef void (*MsSysFaultFn)(uintptr_t address);
MS_NODISCARD bool ms_sys_fault_handler_install(MsSysFaultFn on_fault);

void ms_sys_stdout_prepare(void);
int ms_sys_stdout_write(MsSpan bytes);

void ms_sys_stderr_write(MsSpan bytes);
void ms_sys_standard_streams_open(void);
void ms_sys_ignore_broken_pipe(void);
MS_NORETURN void ms_sys_exit_now(int status);
uint32_t ms_sys_process_id(void);
void ms_sys_fault_record_write(MsSpan bytes);

bool ms_sys_frame_pointer_chain(void);
void ms_sys_unwind(bool (*visit)(uintptr_t, void *), void *context, size_t max_frames);

#endif

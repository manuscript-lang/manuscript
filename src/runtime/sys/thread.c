/* Threads, condition-variable wakeups, monotonic clock, and process id over libuv. */
#define _POSIX_C_SOURCE 200809L

#include <stdatomic.h>
#include <uv.h>

#include "base/alloc.h"
#include "runtime/sys/sys.h"

struct MsSysThread {
  uv_thread_t thread;
};

static _Atomic uint8_t sys_multithreaded;

static MsSysThread *spawn_thread(size_t stack, MsSysThreadFn start, void *arg) {
  MsSysThread *const handle = ms_alloc(sizeof *handle);
  const uv_thread_options_t options = {.flags = stack == 0 ? UV_THREAD_NO_FLAGS : UV_THREAD_HAS_STACK_SIZE,
                                       .stack_size = stack};
  if (uv_thread_create_ex(&handle->thread, &options, start, arg) != 0) {
    ms_free(handle);
    return NULL;
  }
  return handle;
}

MsSysThread *ms_sys_thread_spawn_main(size_t stack, MsSysThreadFn start, void *arg) {
  return spawn_thread(stack, start, arg);
}

MsSysThread *ms_sys_thread_spawn(size_t stack, MsSysThreadFn start, void *arg) {
  /* Publish before thread creation so both parent and child observe multithreaded mode via thread-create happens-before. */
  atomic_store_explicit(&sys_multithreaded, 1, memory_order_release);
  return spawn_thread(stack, start, arg);
}

bool ms_sys_is_multithreaded(void) { return atomic_load_explicit(&sys_multithreaded, memory_order_relaxed) != 0; }

void ms_sys_thread_join(MsSysThread *thread) {
  (void)uv_thread_join(&thread->thread);
  ms_free(thread);
}

struct MsSysSignal {
  uv_mutex_t lock;
  uv_cond_t cond;
  bool sent;
};

MsSysSignal *ms_sys_signal_new(void) {
  MsSysSignal *const sig = ms_alloc(sizeof *sig);
  sig->sent = false;
  if (uv_mutex_init(&sig->lock) != 0) {
    ms_free(sig);
    return NULL;
  }
  if (uv_cond_init(&sig->cond) != 0) {
    uv_mutex_destroy(&sig->lock);
    ms_free(sig);
    return NULL;
  }
  return sig;
}

void ms_sys_signal_free(MsSysSignal *sig) {
  uv_cond_destroy(&sig->cond);
  uv_mutex_destroy(&sig->lock);
  ms_free(sig);
}

bool ms_sys_signal_wait(MsSysSignal *sig, int64_t timeout_ns) {
  const uint64_t start = timeout_ns >= 0 ? uv_hrtime() : 0;
  uv_mutex_lock(&sig->lock);
  while (!sig->sent) {
    if (timeout_ns < 0)
      uv_cond_wait(&sig->cond, &sig->lock);
    else {
      const uint64_t elapsed = uv_hrtime() - start;
      if (elapsed >= (uint64_t)timeout_ns ||
          uv_cond_timedwait(&sig->cond, &sig->lock, (uint64_t)timeout_ns - elapsed) != 0)
        break;
    }
  }
  const bool sent = sig->sent;
  sig->sent = false;
  uv_mutex_unlock(&sig->lock);
  return sent;
}

void ms_sys_signal_send(MsSysSignal *sig) {
  uv_mutex_lock(&sig->lock);
  sig->sent = true;
  uv_mutex_unlock(&sig->lock);
  uv_cond_signal(&sig->cond);
}

struct MsSysMutex {
  uv_mutex_t lock;
};

MsSysMutex *ms_sys_mutex_new(void) {
  MsSysMutex *const m = ms_alloc(sizeof *m);
  if (uv_mutex_init(&m->lock) != 0) {
    ms_free(m);
    return NULL;
  }
  return m;
}

void ms_sys_mutex_lock(MsSysMutex *m) { uv_mutex_lock(&m->lock); }

void ms_sys_mutex_unlock(MsSysMutex *m) { uv_mutex_unlock(&m->lock); }

void ms_sys_mutex_free(MsSysMutex *m) {
  uv_mutex_destroy(&m->lock);
  ms_free(m);
}

uint32_t ms_sys_available_cores(void) {
  const unsigned n = uv_available_parallelism();
  return n == 0 ? 1 : (uint32_t)n;
}
int64_t ms_sys_monotonic_ns(void) { return (int64_t)uv_hrtime(); }
uint32_t ms_sys_process_id(void) { return (uint32_t)uv_os_getpid(); }

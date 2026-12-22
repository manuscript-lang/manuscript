/* runtime/sys/spin.h: lightweight spin lock for tiny cross-thread critical sections. */
#ifndef MS_SYS_SPIN_H
#define MS_SYS_SPIN_H

#include <stdatomic.h>
#include "runtime/sys/sys.h"

typedef struct MsSpin {
  atomic_bool held;
} MsSpin;
#define MS_SPIN_INIT \
  { false }
enum { MS_SPIN_BUSY_LOOPS = 256 };

static inline void ms_cpu_pause(void) {
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__clang__) || defined(__GNUC__))
  __builtin_ia32_pause();
#elif defined(__aarch64__) && (defined(__clang__) || defined(__GNUC__))
  __asm__ volatile("yield");
#endif
}

static inline void ms_spin_lock(MsSpin *lock) {
  unsigned spins = 0;
  while (atomic_exchange_explicit(&lock->held, true, memory_order_acquire)) {
    while (atomic_load_explicit(&lock->held, memory_order_relaxed))
      if (++spins >= MS_SPIN_BUSY_LOOPS)
        ms_sys_yield();
      else
        ms_cpu_pause();
  }
}

static inline void ms_spin_unlock(MsSpin *lock) { atomic_store_explicit(&lock->held, false, memory_order_release); }

#define MS_CACHE_LINE 128

#endif

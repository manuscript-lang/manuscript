/* runtime/sys/malloc_override.c: the C library's allocator, on the runtime heap.
 *
 * A program has one allocator. The functions below replace malloc, free and their relatives for the whole process, so
 * a block from `ms_alloc`, from a vendored library, from libc itself (strdup, getcwd, getaddrinfo) or from a user's
 * `extern fn malloc` is freed by the same code however it is freed. Mixing two heaps cannot happen.
 *
 * Contract: malloc and relatives return NULL and set errno to ENOMEM when the heap cannot grow (a library tests for it;
 * ms_alloc aborts instead). Alignments up to 4096 are served from power-of-two size classes, which the heap places on
 * their own size, and from large blocks, which start on a page; a larger alignment fails with EINVAL.
 * Nothing here may call malloc: the heap maps memory itself (base/heap.h). */
#include <errno.h>
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/heap.h"
#include "base/heap_os.h"
#include "runtime/sys/malloc.h"

/* A block the heap did not make (made before this runtime started, by the dynamic loader's own allocator) goes back to
 * the allocator that made it, found by name, so freeing it is correct and never touches the heap's pages. */
#ifdef __GLIBC__
extern void __libc_free(void *) __attribute__((weak));
extern void *__libc_realloc(void *, size_t) __attribute__((weak));
#define foreign_free(block) (__libc_free != NULL ? __libc_free(block) : (void)0)
#define foreign_realloc(block, size) (__libc_realloc != NULL ? __libc_realloc(block, size) : NULL)
#elif defined(_WIN32)
/* Blocks the C runtime DLL made for itself (_strdup, _fullpath, _getcwd) are freed by the DLL's own free. */
#include <windows.h>
/* The CRT headers declare these names dllimport; defining them here is the point. */
#pragma clang diagnostic ignored "-Winconsistent-dllimport"
static void *ucrt_symbol(const char *name) {
  HMODULE ucrt = GetModuleHandleA("ucrtbase.dll");
  return ucrt == NULL ? NULL : (void *)GetProcAddress(ucrt, name);
}
static void foreign_free(void *block) {
  void (*original)(void *) = (void (*)(void *))ucrt_symbol("free");
  if (original != NULL) original(block);
}
static void *foreign_realloc(void *block, size_t size) {
  void *(*original)(void *, size_t) = (void *(*)(void *, size_t))ucrt_symbol("realloc");
  return original != NULL ? original(block, size) : NULL;
}
#else
#define foreign_free(block) ((void)(block))
#define foreign_realloc(block, size) ((void)(block), (void)(size), (void *)NULL)
#endif

#define MS_MAX_ALIGN 4096u

static void *nomem(void) {
  errno = ENOMEM;
  return NULL;
}

void *malloc(size_t size) {
  void *block = ms_heap_alloc(size);
  return block != NULL ? block : nomem();
}

void *calloc(size_t count, size_t size) {
  size_t total;
  if (__builtin_mul_overflow(count, size, &total)) return nomem();
  void *block = ms_heap_alloc_zeroed(total);
  return block != NULL ? block : nomem();
}

void *realloc(void *block, size_t size) {
  if (block != NULL && !ms_heap_owns(block)) return foreign_realloc(block, size);
  if (block != NULL && size == 0) { /* as glibc: the block is freed and the result is NULL */
    ms_heap_free(block);
    return NULL;
  }
  void *moved = ms_heap_realloc(block, size);
  return moved != NULL ? moved : nomem();
}

void free(void *block) {
  if (block == NULL) return;
  const int saved = errno; /* releasing memory may call the OS; free never changes errno */
  if (ms_heap_owns(block))
    ms_heap_free(block);
  else
    foreign_free(block);
  errno = saved;
}

#ifndef _WIN32
/* The heap's locks must not be held by a thread that does not exist in the child (see ms_heap_lock_all). */
#include <pthread.h>
void ms_malloc_install(void) { pthread_atfork(ms_heap_lock_all, ms_heap_unlock_all, ms_heap_unlock_all); }
#else
void ms_malloc_install(void) {} /* the names are the whole override, and Windows has no fork */
#endif

static size_t usable_of(const void *block) { return block != NULL && ms_heap_owns(block) ? ms_heap_usable(block) : 0; }

#ifdef _WIN32
size_t _msize(void *block) {
  if (block == NULL || ms_heap_owns(block)) return usable_of(block);
  size_t (*original)(void *) = (size_t(*)(void *))ucrt_symbol("_msize");
  return original != NULL ? original(block) : 0;
}

void *_recalloc(void *block, size_t count, size_t size) {
  size_t total;
  if (__builtin_mul_overflow(count, size, &total)) return nomem();
  const size_t old = block != NULL ? _msize(block) : 0;
  void *moved = realloc(block, total);
  if (moved != NULL && total > old) memset((char *)moved + old, 0, total - old);
  return moved;
}
#else
size_t malloc_usable_size(void *block) { return usable_of(block); }
#endif

/* A block of `size` bytes aligned to `alignment`: a power-of-two size of at least the alignment sits on its own size. */
static void *aligned(size_t alignment, size_t size) {
  if (alignment <= 16) return malloc(size);
  if (alignment > MS_MAX_ALIGN || (alignment & (alignment - 1)) != 0) {
    errno = EINVAL;
    return NULL;
  }
  size_t want = size > alignment ? size : alignment;
  if (want > SIZE_MAX / 2) return nomem();
  size_t pow2 = alignment;
  while (pow2 < want) pow2 <<= 1;
  return malloc(pow2);
}

#ifdef _WIN32
/* The CRT's aligned family frees with its own _aligned_free; here an aligned block is an ordinary heap block. */
void *_aligned_malloc(size_t size, size_t alignment) { return aligned(alignment, size); }
void _aligned_free(void *block) { free(block); }
void *_aligned_realloc(void *block, size_t size, size_t alignment) {
  if (alignment <= 16 || block == NULL) return block == NULL ? aligned(alignment, size) : realloc(block, size);
  void *moved = aligned(alignment, size);
  if (moved == NULL) return NULL;
  const size_t old = _msize(block);
  memcpy(moved, block, old < size ? old : size);
  free(block);
  return moved;
}
#else
int posix_memalign(void **out, size_t alignment, size_t size) {
  if (alignment < sizeof(void *) || (alignment & (alignment - 1)) != 0) return EINVAL;
  void *block = aligned(alignment, size);
  if (block == NULL) return errno == EINVAL ? EINVAL : ENOMEM;
  *out = block;
  return 0;
}

void *aligned_alloc(size_t alignment, size_t size) { return aligned(alignment, size); }

void *memalign(size_t alignment, size_t size) { return aligned(alignment, size); }

void *valloc(size_t size) { return aligned(4096, size); }

void *pvalloc(size_t size) {
  const size_t rounded = (size + 4095u) & ~(size_t)4095u;
  return aligned(4096, rounded < size ? SIZE_MAX : rounded);
}
#endif

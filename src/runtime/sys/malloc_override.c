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
#ifdef __linux__ /* macOS and Windows take their own route (zone, CRT); see design/proposals/one-allocator.md */
#include <errno.h>
#include <malloc.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "base/heap.h"
#include "base/heap_os.h"

/* A block the heap did not make (made before this runtime started, by the dynamic loader's own allocator) goes back to
 * the allocator that made it, found by name, so freeing it is correct and never touches the heap's pages. */
#ifdef __GLIBC__
extern void __libc_free(void *) __attribute__((weak));
extern void *__libc_realloc(void *, size_t) __attribute__((weak));
#define foreign_free(block) (__libc_free != NULL ? __libc_free(block) : (void)0)
#define foreign_realloc(block, size) (__libc_realloc != NULL ? __libc_realloc(block, size) : NULL)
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
  if (ms_heap_owns(block))
    ms_heap_free(block);
  else
    foreign_free(block);
}

static size_t usable_of(const void *block) { return block != NULL && ms_heap_owns(block) ? ms_heap_usable(block) : 0; }

size_t malloc_usable_size(void *block) { return usable_of(block); }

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

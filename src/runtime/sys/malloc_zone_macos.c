/* runtime/sys/malloc_zone_macos.c: the C library's allocator, on the runtime heap, on macOS.
 *
 * macOS cannot swap `malloc` by defining the name (two-level namespaces keep system libraries on their own). It does
 * let a process register a malloc zone and make it the default: every `malloc`/`free`, from any library, then goes
 * through the zone. Free and realloc ask each zone whether it owns a pointer (`size`), so blocks made before the zone
 * was registered stay with the default zone: this zone answers 0 for a pointer the heap did not make. */
#include <errno.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <string.h>

#include "base/heap.h"
#include "base/heap_os.h"
#include "runtime/sys/malloc.h"

#ifdef __aarch64__
#define MS_MAX_ALIGN 16384u
#else
#define MS_MAX_ALIGN 4096u
#endif

static size_t zone_size(malloc_zone_t *zone, const void *block) {
  (void)zone;
  return block != NULL && ms_heap_owns(block) ? ms_heap_usable(block) : 0;
}

static void *zone_malloc(malloc_zone_t *zone, size_t size) {
  (void)zone;
  void *block = ms_heap_alloc(size);
  if (block == NULL) errno = ENOMEM;
  return block;
}

static void *zone_calloc(malloc_zone_t *zone, size_t count, size_t size) {
  (void)zone;
  size_t total;
  void *block = NULL;
  if (!__builtin_mul_overflow(count, size, &total)) block = ms_heap_alloc_zeroed(total);
  if (block == NULL) errno = ENOMEM;
  return block;
}

/* A power-of-two size of at least the alignment sits on its own size (see malloc_override.c). */
static void *zone_memalign(malloc_zone_t *zone, size_t alignment, size_t size) {
  if (alignment <= 16) return zone_malloc(zone, size);
  if (alignment > MS_MAX_ALIGN || (alignment & (alignment - 1)) != 0) return NULL;
  size_t want = size > alignment ? size : alignment;
  size_t pow2 = alignment;
  while (pow2 < want && pow2 != 0) pow2 <<= 1;
  return pow2 == 0 ? NULL : zone_malloc(zone, pow2);
}

static void *zone_valloc(malloc_zone_t *zone, size_t size) { return zone_memalign(zone, MS_MAX_ALIGN, size); }

static void zone_free(malloc_zone_t *zone, void *block) {
  (void)zone;
  const int saved = errno;
  ms_heap_free(block);
  errno = saved;
}

static void zone_free_definite_size(malloc_zone_t *zone, void *block, size_t size) {
  (void)size;
  zone_free(zone, block);
}

static void *zone_realloc(malloc_zone_t *zone, void *block, size_t size) {
  (void)zone;
  void *moved = ms_heap_realloc(block, size);
  if (moved == NULL && size != 0) errno = ENOMEM;
  return moved;
}

static void zone_destroy(malloc_zone_t *zone) { (void)zone; }

static size_t zone_good_size(malloc_zone_t *zone, size_t size) {
  (void)zone;
  return size;
}

static boolean_t zone_claimed_address(malloc_zone_t *zone, void *block) {
  (void)zone;
  return ms_heap_owns(block);
}

static kern_return_t zone_enumerator(task_t task, void *context, unsigned type, vm_address_t zone,
                                     memory_reader_t reader, vm_range_recorder_t recorder) {
  (void)task, (void)context, (void)type, (void)zone, (void)reader, (void)recorder;
  return KERN_SUCCESS;
}

static boolean_t zone_check(malloc_zone_t *zone) {
  (void)zone;
  return true;
}
static void zone_print(malloc_zone_t *zone, boolean_t verbose) { (void)zone, (void)verbose; }
static void zone_log(malloc_zone_t *zone, void *address) { (void)zone, (void)address; }
static void zone_lock(malloc_zone_t *zone) {
  (void)zone;
  ms_heap_lock_all();
}
static void zone_unlock(malloc_zone_t *zone) {
  (void)zone;
  ms_heap_unlock_all();
}
static void zone_statistics(malloc_zone_t *zone, malloc_statistics_t *stats) {
  (void)zone;
  memset(stats, 0, sizeof *stats);
}
static size_t zone_pressure_relief(malloc_zone_t *zone, size_t goal) {
  (void)zone, (void)goal;
  return 0;
}

static malloc_introspection_t introspection = {
    .enumerator = zone_enumerator,
    .good_size = zone_good_size,
    .check = zone_check,
    .print = zone_print,
    .log = zone_log,
    .force_lock = zone_lock,
    .force_unlock = zone_unlock,
    .statistics = zone_statistics,
    .zone_locked = NULL,
    .enable_discharge_checking = NULL,
    .disable_discharge_checking = NULL,
    .discharge = NULL,
    .reinit_lock = zone_unlock,
};

static malloc_zone_t zone = {
    .size = zone_size,
    .malloc = zone_malloc,
    .calloc = zone_calloc,
    .valloc = zone_valloc,
    .free = zone_free,
    .realloc = zone_realloc,
    .destroy = zone_destroy,
    .zone_name = "manuscript",
    .batch_malloc = NULL,
    .batch_free = NULL,
    .introspect = &introspection,
    .version = 10,
    .memalign = zone_memalign,
    .free_definite_size = zone_free_definite_size,
    .pressure_relief = zone_pressure_relief,
    .claimed_address = zone_claimed_address,
};

/* Registered first thing at start (a static library member nothing references would never run a constructor). `malloc` takes the first zone in the process's list, and the system keeps more than one
 * (the default zone and a purgeable one), so every zone but ours is moved behind it: unregistered and registered again
 * goes to the end. Free and realloc still reach those zones for the blocks they made. */
enum { MAX_ZONES = 32 };

void ms_malloc_install(void) {
  malloc_zone_t *purgeable = malloc_default_purgeable_zone(); /* made now so it is in the list below */
  (void)purgeable;
  malloc_zone_register(&zone);
  vm_address_t *listed = NULL;
  unsigned count = 0;
  if (malloc_get_all_zones(mach_task_self(), NULL, &listed, &count) != KERN_SUCCESS) return;
  malloc_zone_t *others[MAX_ZONES];
  unsigned kept = 0;
  for (unsigned at = 0; at < count && kept < MAX_ZONES; at++)
    if ((malloc_zone_t *)listed[at] != &zone) others[kept++] = (malloc_zone_t *)listed[at];
  for (unsigned at = 0; at < kept; at++) {
    malloc_zone_unregister(others[at]);
    malloc_zone_register(others[at]);
  }
}

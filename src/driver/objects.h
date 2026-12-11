/* driver/objects.h: the one loop every backend's objects go through: key each unit, look it up in the object cache, make
 * the misses, check and store them. A backend is a key function and up to four steps. */
#ifndef MS_DRIVER_OBJECTS_H
#define MS_DRIVER_OBJECTS_H

#include "base/cache.h"
#include "base/strbuild.h"

/* One unit of a build (a CGU, a file, or the `ms_tables` object) on its way to an object file. */
typedef struct BackendUnit {
  MsStrBuild ir;     /* LLVM IR text, between the LLVM backend's steps */
  MsStrBuild object; /* the object's bytes, from a backend that makes them in memory, until they are on disk */
  MsStrBuild path;   /* the object file: in the cache after a hit or a store, otherwise in the build's scratch directory */
  uint8_t cache_key[MS_CACHE_KEY_LEN];
  bool keyed;   /* the backend keyed and looked this unit up itself: `has_key`, `cache_hit` and `path` are set */
  bool has_key;
  bool cache_hit;
  bool cache_stored;
} BackendUnit;

/* Unit `u` of the build. Steps of one round run on several threads at once, each on its own unit. */
typedef bool ObjectStep(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why);

typedef struct ObjectBackend {
  void *ctx;
  /* The cache key of unit `u`. Runs on several threads; `worker` is below MS_PARALLEL_MAX_WORKERS. */
  void (*key)(void *ctx, size_t worker, uint32_t u, uint8_t out_key[MS_CACHE_KEY_LEN]);
  /* Runs once on the calling thread, after the lookups and before the steps, when some unit missed. */
  bool (*begin)(void *ctx, MsStrBuild *why);
  /* Each step runs on every missed unit before the next step starts; NULL ends the list. */
  ObjectStep *steps[4];
  bool writes_files; /* the steps write the file `unit->path` themselves instead of filling `unit->object` */
} ObjectBackend;

/* Where a build's object files go until they are linked. */
typedef struct ObjectScratch {
  MsSpan output; /* the executable being built: the scratch directory is made beside it, when first needed */
  MsString dir;  /* empty until then */
} ObjectScratch;

/* Runs the loop over `units[0..count)`; `cache` may be NULL. Afterwards every unit names its object file in `path`. */
MS_NODISCARD bool ms_objects_make(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch,
                                  BackendUnit *units, uint32_t count, MsStrBuild *why);

/* Removes the scratch directory, if one was made. */
void ms_objects_scratch_free(ObjectScratch *scratch);

#endif

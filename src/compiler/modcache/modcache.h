/* compiler/modcache/modcache.h: the `.msmod` store of checked module bodies (the `MsModuleStore` the checker is given),
 * and the helpers every module-keyed cache shares (module ids, sorted dependency hashing, prune bookkeeping). */
#ifndef MS_COMPILER_MODCACHE_MODCACHE_H
#define MS_COMPILER_MODCACHE_MODCACHE_H

#include "compiler/modcache/modcache_internal.h"

/* A store over `cache` for one check run: pass `&module_cache->store` as `MsCheckOptions.modules`. */
typedef struct MsModuleCache {
  MsModuleStore store;
  MsModCache state;
  MsCache *cache;
} MsModuleCache;

void ms_modcache_open(MsModuleCache *out, MsCache *cache);

/* Shared by the module-keyed caches (`.msmod`, ownership summaries, link units). */
typedef struct MsModIdItem {
  uint32_t module;
  MsSpan id;
} MsModIdItem;

void ms_modcache_id_scope(const MsCheckProgram *program, MsScope *out);
MS_NODISCARD bool ms_modcache_find_module(const MsCheckProgram *program, const MsScope *by_id, MsSpan id_span,
                                          uint32_t *out_module);
void ms_modcache_hash_sorted(struct MsSha256 *h, MsModIdItem *items, size_t n, const uint8_t (*hashes)[64]);
void ms_modcache_finish(MsCache *store, const char *label, uint32_t hits, uint32_t misses, const uint8_t (*keys)[32],
                        const bool *eligible, uint32_t nuser, bool defer_prune, MsStrBuild *keep_keys_out,
                        bool *any_stored_out, bool stored_now);

#endif

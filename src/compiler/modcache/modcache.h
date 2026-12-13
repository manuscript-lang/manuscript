/* compiler/modcache/modcache.h: canonical per-module API keys and shared helpers for module-keyed caches
 * (ownership summaries, link units). */
#ifndef MS_COMPILER_MODCACHE_MODCACHE_H
#define MS_COMPILER_MODCACHE_MODCACHE_H

#include "base/cache.h"
#include "compiler/check/program.h"

struct MsSha256;

/* Populates `mod_key` / `has_mod_key` on each eligible user module of `program` when `store` is active. */
void ms_modcache_compute_keys(MsCheckProgram *program, const MsCache *store);

/* Shared by the module-keyed caches (ownership summaries, link units). */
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

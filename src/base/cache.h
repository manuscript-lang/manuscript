/* base/cache.h: lock-free, generation-scoped content-addressed artifact cache (`.ms-cache/`).
 *
 * Layout:
 *   <root>/<compiler_id_16>/obj/<xx>/<key32>.o
 *   <root>/<compiler_id_16>/mod/<xx>/<key32>.msmod
 *   <root>/<compiler_id_16>/link/<xx>/<key32>.mslink
 *   <root>/<compiler_id_16>/pin/<id>/<key32>.o, pin/<id>.lock   (per-handle hard links to the objects it uses)
 *
 * Keys are 32 lowercase hex characters (128-bit truncated SHA-256). Writes use a sibling temporary file
 * plus atomic rename; a read-only cache directory degrades cleanly to uncached mode. */
#ifndef MS_BASE_CACHE_H
#define MS_BASE_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "base/safe.h"
#include "base/strbuild.h"
#include "base/string.h"

enum { MS_CACHE_ID_LEN = 16, MS_CACHE_KEY_LEN = 32, MS_CACHE_DEFAULT_MAX_MB = 512, MS_CACHE_KEEP_GENERATIONS = 2 };

typedef enum MsCacheMode {
  MS_CACHE_OFF,
  MS_CACHE_ON,
  MS_CACHE_VERIFY,
} MsCacheMode;

typedef struct MsCache {
  MsCacheMode mode;
  MsString root; /* e.g. `<workspace>/.ms-cache` or standalone user cache dir */
  MsString gen_dir; /* `<root>/<compiler_id_16>` */
  MsString obj_dir; /* `<root>/<compiler_id_16>/obj` */
  MsString mod_dir; /* `<root>/<compiler_id_16>/mod` */
  MsString link_dir; /* `<root>/<compiler_id_16>/link` */
  MsString compiler_id; /* 16 lowercase hex chars */
  uint64_t max_bytes;
  bool writable;
  bool locked; /* holds a shared lock on `<gen_dir>/.lock` until close, so pruning leaves this generation alone */
  int lock_fd; /* the descriptor of that lock; meaningful only while `locked` */
  MsString pin_dir; /* `<gen_dir>/pin/<unique>`: second names of the objects this handle returned, so a prune by a
                     * concurrent compiler cannot remove an object before this one links it; empty when unavailable */
  int pin_fd; /* the exclusive lock on `<pin_dir>.lock` that marks the pins live; meaningful while `pin_dir` is set */
  uint64_t stored_bytes; /* bytes this handle stored since the last prune; updated atomically by stores */
} MsCache;

/* Cache mode from `MS_CACHE`: unset/on -> ON, `off`/`0` -> OFF, `verify` -> VERIFY. */
MsCacheMode ms_cache_mode_from_env(void);

/* Maximum cache size in bytes from `MS_CACHE_MAX_MB` (default MS_CACHE_DEFAULT_MAX_MB MiB). */
uint64_t ms_cache_max_bytes_from_env(void);

/* Appends the standalone user cache directory (`MANUSCRIPT_CACHE_DIR`, else host cache dir) to `out`. */
void ms_cache_user_dir(MsStrBuild *out);

/* Appends `MANUSCRIPT_CACHE_DIR` when set, else `<project_root>/.ms-cache` when `project_root` is non-empty, else
 * `ms_cache_user_dir`. */
void ms_cache_resolve_root(MsSpan project_root, MsStrBuild *out);

/* Reads the embedded build ID of a native binary (ELF `.note.gnu.build-id`, Mach-O `LC_UUID`, or PE RSDS GUID),
 * falling back to SHA-256 of the file, and writes 16 lowercase hex digits to `out`. False if the file cannot be read. */
MS_NODISCARD MS_NONNULL bool ms_cache_binary_id(MsSpan path, uint8_t out[MS_CACHE_ID_LEN]);

/* Cached 16-hex build ID of the running executable (computed once per process; fallback `version` hash). */
MsSpan ms_cache_compiler_id(MsSpan version_fallback);

/* Writes a 32-hex (128-bit truncated SHA-256) cache key over `data` to `out`. */
MS_NONNULL void ms_cache_key_hex(MsSpan data, uint8_t out[MS_CACHE_KEY_LEN]);

/* Opens a cache handle under `root` for `compiler_id` (16 hex). Never fails the build on read-only paths. */
void ms_cache_open(MsCache *cache, MsSpan root, MsSpan compiler_id, MsCacheMode mode, uint64_t max_bytes);

void ms_cache_close(MsCache *cache);

/* Appends `<obj_dir>/<key[0..2]>/<key>.o` to `out`. */
void ms_cache_obj_path(const MsCache *cache, MsSpan key, MsStrBuild *out);

/* Appends `<mod_dir>/<key[0..2]>/<key>.msmod` to `out`. */
void ms_cache_mod_path(const MsCache *cache, MsSpan key, MsStrBuild *out);

/* Appends `<link_dir>/<key[0..2]>/<key>.mslink` to `out`. */
void ms_cache_link_path(const MsCache *cache, MsSpan key, MsStrBuild *out);

/* True when a non-empty cached `.o` exists for `key`; appends the path of its pin (a second name that lives until
 * `ms_cache_close`) to `path_out` and refreshes its mtime. Without a pin directory (a cache it cannot write) it
 * appends the entry path itself. */
MS_NODISCARD bool ms_cache_lookup(const MsCache *cache, MsSpan key, MsStrBuild *path_out);

/* Atomically stores `bytes` for `key`; appends the path of its pin to `path_out` when non-NULL.
 * Returns false if unwritable or a requested path cannot be pinned; callers retain their compiled object. */
MS_NODISCARD bool ms_cache_store(MsCache *cache, MsSpan key, MsSpan bytes, MsStrBuild *path_out);

/* In VERIFY mode: if an entry already exists for `key`, checks byte equality against `fresh_bytes`.
 * Returns true on match or miss; false with an explanation in `why` on byte mismatch. */
MS_NODISCARD bool ms_cache_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why);

/* True when a non-empty cached `.msmod` exists for `key`; appends its bytes to `bytes_out` and refreshes its mtime. */
MS_NODISCARD bool ms_cache_mod_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out);

/* Atomically stores `.msmod` `bytes` for `key`. Returns false if unwritable. */
MS_NODISCARD bool ms_cache_mod_store(MsCache *cache, MsSpan key, MsSpan bytes);

/* In VERIFY mode: if a `.msmod` entry already exists for `key`, checks byte equality against `fresh_bytes`. */
MS_NODISCARD bool ms_cache_mod_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why);

/* True when a non-empty cached `.mslink` exists for `key` (only in ON mode); appends its bytes to `bytes_out`. */
MS_NODISCARD bool ms_cache_link_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out);

/* Atomically stores `.mslink` `bytes` for `key`. Returns false if unwritable. */
MS_NODISCARD bool ms_cache_link_store(MsCache *cache, MsSpan key, MsSpan bytes);

/* In VERIFY mode: if a `.mslink` entry already exists for `key`, checks byte equality against `fresh_bytes`. */
MS_NODISCARD bool ms_cache_link_verify_bytes(const MsCache *cache, MsSpan key, MsSpan fresh_bytes, MsStrBuild *why);

/* True when a non-empty `.stamp` exists for `key` (only in ON mode); appends its bytes to `bytes_out`. */
MS_NODISCARD bool ms_cache_stamp_lookup(const MsCache *cache, MsSpan key, MsStrBuild *bytes_out);

/* Atomically stores `.stamp` `bytes` for `key`. Returns false if unwritable. */
MS_NODISCARD bool ms_cache_stamp_store(MsCache *cache, MsSpan key, MsSpan bytes);

/* Portable regular-file stat (size + mtime in nanoseconds). Returns false if missing or a directory. */
MS_NODISCARD bool ms_cache_stat_file(MsSpan path, uint64_t *size_out, int64_t *mtime_ns_out);

/* Prunes old `<compiler_id>` generation dirs beyond MS_CACHE_KEEP_GENERATIONS and sweeps LRU `.o`, `.msmod`,
 * `.mslink`, and `.stamp` files in the active generation down to 80% of `cache->max_bytes`, keeping any key
 * listed in `keep_keys`. Also removes stale `.tmp.*` files older than 1 hour. The active generation is measured
 * only when its size ledger (`<gen_dir>/size`: the size at the last measure plus the bytes stores recorded since)
 * is missing or above `max_bytes`; the old generations are always checked. */
void ms_cache_prune(MsCache *cache, const MsSpan *keep_keys, size_t keep_count);

/* Removes `root` (`.ms-cache/`) recursively. Sets `*existed` to true when `root` existed before removal. */
bool ms_cache_clean(MsSpan root, bool *existed);

#endif

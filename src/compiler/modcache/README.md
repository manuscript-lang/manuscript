# src/compiler/modcache

Canonical per-module API keys (`mod_key`) and shared helpers for module-keyed caches (`compiler/own` ownership summaries and `driver/units` object units). Includes `compiler/check`; `check` never includes it.

- `mod_cache.c`: module API hashing (`ms_modcache_compute_keys`) and shared helpers (`ms_modcache_id_scope`, `ms_modcache_find_module`, `ms_modcache_hash_sorted`, `ms_modcache_finish`).

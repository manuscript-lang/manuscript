# src/compiler/modcache

The `.msmod` store of checked module bodies, kept outside the checker. Includes `compiler/check`; `check` never includes it.

- `mod_cache.c`: module API hashing, per-module keys, the `MsModuleStore` hooks (`ms_modcache_open`), and the helpers every module-keyed cache shares (`ms_modcache_id_scope`, `ms_modcache_find_module`, `ms_modcache_hash_sorted`, `ms_modcache_finish`; the ownership cache and the unit planner use them).
- `mod_codec.c`: encoding and decoding one module's bindings, types, facts and diagnostics.
- `check` asks a `MsModuleStore` (`program.h`) to `try_load` and `save` each user module; with no store it checks everything.

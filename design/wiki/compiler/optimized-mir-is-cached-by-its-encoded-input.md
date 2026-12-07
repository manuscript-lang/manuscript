[Wiki](../index.md) › [Compiler and build](index.md)

# Optimized MIR is cached by its encoded input

Verified (2026-12-07): `cli/backend.c` `optimize_cached` hashes `mir_encode` of the module (plus `compact`) after `mir_pipeline_prepare` and reuses the stored optimizer output. Design: `design/proposals/optimized-mir-cache.md`.

- A new field in a MIR structure must be added to `compiler/mir/mir_codec.c`, in one place that serves both directions. The header stores `sizeof` of the structures, so a size change refuses old entries, but a same-size change does not.
- Check a codec change with `MS_CACHE=verify` and `ctest -R cache_run`: a decoded module must give the same per-file object keys as a fresh one. `MirFunc.entry` holds two words per slot, and an array coded with one made keys differ silently.
- Indexes by name (`by_func`, `by_type`, `by_extern`) are not encoded; `mir_decls_reindex` rebuilds them.
- The per-function version needs the whole-program analyses (entry ranges, interface facts, specialization) as explicit inputs first. The optimizer is not function-local.

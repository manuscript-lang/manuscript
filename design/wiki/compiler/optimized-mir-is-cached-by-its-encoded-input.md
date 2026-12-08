[Wiki](../index.md) › [Compiler and build](index.md)

# Optimized MIR codec and why whole-module MIR caching was removed

Verified (2026-12-07): `cli/backend.c` no longer runs whole-module `optimize_cached`. On `ms1` (278 modules, ~160k lines), whole-module MIR caching added +1.4 s on cold builds, +1.0 s on every real edit (double-encoding 32.2 MB), and +32.2 MB/edit of disk bloat in `mod/` while missing on every real edit (`design/proposals/build-cache-redesign.md`). Per-CGU `.o` + `.mslink` + output-stamp caching handles warm and incremental builds without bloating disk.

`compiler/mir/mir_persist.c` remains intact for future per-function MIR caching once cross-function analyses are explicit inputs:
- A new field in a MIR structure must be added to `compiler/mir/mir_persist.c`, in one place that serves both directions. The header stores `sizeof` of the structures, so a size change refuses old entries, but a same-size change does not.
- Indexes by name (`by_func`, `by_type`, `by_extern`) are not encoded; `mir_decls_reindex` rebuilds them.
- A per-function MIR cache needs whole-program analyses (entry ranges, interface facts, specialization) as explicit inputs first, since the optimizer is not function-local.

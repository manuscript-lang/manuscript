[Wiki](../index.md) › [Compiler and build](index.md)

# Optimized MIR codec and why whole-module MIR caching was removed

Verified (2026-12-07): `cli/backend.c` no longer runs whole-module `optimize_cached`. On `ms1` (278 modules, ~160k lines), whole-module MIR caching added +1.4 s on cold builds, +1.0 s on every real edit (double-encoding 32.2 MB), and +32.2 MB/edit of disk bloat in `mod/` while missing on every real edit (`design/proposals/build-cache-redesign.md`). Per-CGU `.o` + `.mslink` + output-stamp caching handles warm and incremental builds without bloating disk.

Deleted (2026-12-09): the binary MIR codec (`mir_encode`/`mir_decode`, about 300 lines in `mir_persist.c`) had no caller left, so it was removed; `git show b3b64778:src/compiler/mir/mir_persist.c` has it. A future per-function MIR cache needs whole-program analyses (entry ranges, interface facts, specialization) as explicit inputs first, since the optimizer is not function-local, and should reuse the bidirectional codec style of `check/mod_codec.c` rather than a second hand-written codec.

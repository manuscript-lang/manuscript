[Wiki](../index.md) › [Compiler](index.md)

# Ownership of a module reads its bodies and callee signatures only

Verified (2026-12-09): every pass in `src/compiler/own` runs for one module at a time (`ms_own_module`) and reads that module's checked bodies plus the signatures of what it calls. Facts (`uses`, `last`, `result_borrows`, closers) and diagnostics were identical to the pass-by-pass order on the whole corpus and `tools/ms1`, and with modules run in reverse. Declared result borrows are filled for all modules first (`ms_own_declared_borrows`), from signatures.

Consequence: ownership facts are cached under the module key (`mod_key`). There is no ownership key, summary hash or wave schedule. Two conditions keep that sound. The key must see every signature mark ownership reads, including a `&` the type table drops (inside `&T!`, on a field: `hash_written_refs` in `check/mod_cache.c`); a new mark needs the same. And facts are stored only from a run that reported nothing anywhere, because a finding in one module stops gated passes in the others.

Do not add a fact one module's pass computes from a body and another module's pass reads: it would be stale under a cache hit and would depend on module order. The last such fact was `callee_may_hold_error`; `?` on a borrowed result is now judged from the held argument types (`borrows_a_place`). Passes that once ran only while nothing was reported keep that order through the tiers in `own.c`.

Apply when: adding an ownership pass, fact or cache field, or a check that asks what a callee does.
Evidence: `src/compiler/own/own.c` (`ms_own_module`, tiers), `src/compiler/own/own_cache.c` (`ms_own_check_cached`), `design/proposals/ownership-per-module-from-signatures.md`.
Verify: `ctest -R cache_run` (`own_probe`, `ref_probe`, `field_probe`, `gate_probe`); `tests/diagnostics/ownership/try-borrowed-result-held-type-can-hold-error.ms`.

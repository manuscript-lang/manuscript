[Wiki](../index.md) › [Compiler and build](index.md)

# The Debug back end is Cranelift behind a shared library, one object for the whole program

Decision (Chinmay, 2026-11-29): Debug never falls back to LLVM; a missing library or an unlowerable program is a build error, and `MS_CRANELIFT=off` is gone. Decision (Chinmay, 2026-11-25): Cranelift is built by `manuscript-lang/cranelift-bundle` as a shared library with a C shim, fetched and loaded by path like libLLVM; no Cranelift patch lives in this repo and every MIR op must lower to it. `compiler/emit_cl` mirrors `compiler/emit` file for file; a rule decided in MIR is not decided again there.

Verified (2026-11-25): a YAML parse and print program builds in Debug in 0.50 s wall and 0.64 s CPU instead of 1.33 s and 3.3 s, and the e2e fixtures run with the same output. Pitfalls that cost time: Cranelift's unsigned 64-bit to `f32` conversion panics on x64 (the emitter halves with a sticky bit instead); a Float32 returned by an `msrt_*` function is already a double; `Decimal` hashes by address in `msstd_value_hash`, so a test passes under LLVM only because two stack copies share a cell.

Verified (2026-12-02): the self-hosted `compiler/emit_cl` must emit the same runtime fault output as Release: `ms_tables` (function and line tables read from the library's code ranges, `cl_tables.ms`) and the `msrt_fault_*` / `msrt_post_*` calls for failed checks. A bare trap printed nothing and moved the Debug `run` conformance count 94 below its Release count.

Verified (2026-12-03): `tools/ms1/scripts/selfhost-check.ms` replays `parse`, `check`, `run` and `test` with the self-hosted compiler, `run` and `test` once per back end (`<phase>-debug` lines of `tools/ms1/scripts/selfhost-baseline.txt` are Cranelift). Before it did, Debug `test` passed 36 of 805 fixtures against 416 in Release: `msrt_panic` was a native with two MIR result types (`Never` from the standard library, `Void` from the checker), Cranelift declares a native once from its first call, and a call that wrote a result its signature did not reserve crashed the compiler. `mir_ty_of` now maps `Never` to `Void` where MIR is built. Two functions that share a source name get distinct symbols in `emit_cl`, and `MOP_STR_JOIN` and `MOP_STR_JOIN_GROW` lower there. Drop glue is not ported by hand: the MIR glue thread builds it once for both back ends.

Apply when: changing `src/compiler/emit_cl`, the bundle's C API, or anything that decides how Debug objects are written.
Evidence: [proposal](../../proposals/cranelift-debug-backend.md), `src/compiler/emit_cl/`.
Verify: `MS_CRANELIFT=<libcranelift> ms test <fixture>` builds and matches the LLVM output.

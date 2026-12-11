[Wiki](../index.md) › [Compiler and build](index.md)

# LLVM resolves interface calls only from vtables it can read

Verified: when vtables lived in another object (the Rust Cranelift object), LLVM saw them as `external global i8` and kept every interface call indirect, even right after `iface.new` in the same function (one `Source` over a list: 4.3 ns per item through the interface, 1.8 concrete). The C emitter writes the vtables into the LLVM module itself (`src/compiler/emit/emit.c`), so the call folds to a direct call and inlines (1.8 ns; a two-stage `Source` chain 12 to 2.7 ns). Addresses and `iface.is` are unchanged.

A value LLVM cannot trace (pulled from a runtime cell, or stored in a heap box across a loop) stays indirect; keep hot interface values in locals and fields, not runtime tables.

Because the C emitter no longer marks user functions `noinline` (`emit_func.c` keeps `noinline` only for `MINL_NEVER` and emits `alwaysinline` for `MINL_ALWAYS`), LLVM's `default<O3>` inliner folds known vtable loads directly into inlined method calls. In multi-CGU Release builds (`mir_cgu.c`, `emit.c`), referenced read-only function-pointer tables (vtables) and small/alwaysinline callees are emitted `available_externally` so LLVM devirtualizes and inlines interface calls across file boundaries too, while `llvm_inproc.c` extracts exact `DILocation` `inlinedAt` chains for fault stack traces.

See [bench/perf/iface](../../../bench/perf/iface/README.md) and [bench/perf/streams](../../../bench/perf/streams/README.md).

Apply when: changing how vtables reach LLVM, how cross-CGU `available_externally` functions/vtables are emitted, or chasing the cost of an interface call in a release build.
Evidence: `src/compiler/emit/emit.c`, `src/compiler/mirdata/mir_cgu.c`, [iface](../../../bench/perf/iface/README.md), [streams](../../../bench/perf/streams/README.md).
Verify: `make conform`; `bench/perf/iface`; `bench/perf/streams`.

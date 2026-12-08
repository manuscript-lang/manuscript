[Wiki](../index.md) › [Compiler and build](index.md)

# LLVM resolves interface calls only from vtables it can read

Verified: when vtables lived in another object (the Rust Cranelift object), LLVM saw them as `external global i8` and kept every interface call indirect, even right after `iface.new` in the same function (one `Source` over a list: 4.3 ns per item through the interface, 1.8 concrete). The C emitter writes the vtables into the LLVM module itself (`src/compiler/emit/emit.c`), so the call folds to a direct call and inlines (1.8 ns; a two-stage `Source` chain 12 to 2.7 ns). Addresses and `iface.is` are unchanged.

A value LLVM cannot trace (pulled from a runtime cell, or stored in a heap box across a loop) stays indirect; keep hot interface values in locals and fields, not runtime tables.

Because the C emitter marks user functions `noinline` in LLVM IR to preserve fault stack traces ([fault locations](fault-locations-name-the-failing-operation-s-statement-witho.md)), LLVM can fold a known vtable load to a direct call of the method thunk but cannot inline it. `opt_inline_iface.c` (inside `opt_inline`) devirtualises `call.method` on known-vtable receivers (`iface.new`, `iface.borrow`, local slots, constant fields) into `iface.data` + a direct `call` to the method thunk, specialises callees taking a known-vtable interface argument, and lets `opt_inline` inline `MFK_METHOD` thunks while preserving MIR scope chains for fault traces.

See [bench/perf/iface](../../../bench/perf/iface/README.md) and [bench/perf/streams](../../../bench/perf/streams/README.md).

Apply when: changing how vtables reach LLVM, how `opt_inline` devirtualises or specialises interface calls, or chasing the cost of an interface call in a release build.
Evidence: `src/compiler/emit/emit.c`, `src/compiler/emit/emit_wide.c`, `src/compiler/opt/opt_inline_iface.c`, [iface](../../../bench/perf/iface/README.md), [streams](../../../bench/perf/streams/README.md).
Verify: `make conform`; `bench/perf/iface`; `bench/perf/streams`.

[Wiki](../index.md) › [Compiler and build](index.md)

# Addresses are LLVM pointers, handles stay words

Decision (2026-12-09): a MIR `ptr` value has leaf `MIR_LEAF_PTR` and lives in an LLVM `ptr` register: a slot is its alloca, a field address is a `getelementptr`, and `var` parameters, arguments and phis are `ptr`. Before, addresses were `i64` with `ptrtoint` at the slot and `inttoptr` at each use, which hid the slot from LLVM's promotion and needed text-level address forwarding in `emit_passes.c`. Cranelift and memory treat the leaf as a 64-bit word.

Handles the runtime owns (list buffers, boxed blocks, interface data, string words, fixed arrays) stay `MIR_LEAF_I64` and are cast where they are read. Use `emit_leaf_as`, `emit_define_leaf`, `emit_define_offset` and `emit_alloc`; never print `i64 %v<n>` for a value that can be a MIR `ptr`. Indirect callees (closure functions, vtable thunks, block drop and clone) take their first argument as `ptr`.

Verified (callgrind, spike `vec.ms`): a record of `ptr` fields kept behind `var` now stays in registers, 286M to 254M instructions. Measured side effect: once slots stop escaping, LLVM makes other loop and register choices, so single programs moved both ways in `perf-counts` (append -17%, strcmp +33%, lz +7%; total +0.7%). The emitted IR for those is equal or smaller; do not chase them with emitter special cases.

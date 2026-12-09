[Wiki](../index.md) › [Compiler and build](index.md)

# Addresses are LLVM pointers, handles stay words

Decision (2026-12-09): a MIR `ptr` value has leaf `MIR_LEAF_PTR` and lives in an LLVM `ptr` register: a slot is its alloca, a field address is a `getelementptr`, and `var` parameters, arguments and phis are `ptr`. Before, addresses were `i64` with `ptrtoint` at the slot and `inttoptr` at each use, which hid the slot from LLVM's promotion and needed text-level address forwarding in `emit_passes.c`. Cranelift and memory treat the leaf as a 64-bit word.

Handles the runtime owns (list buffers, boxed blocks, interface data, string words, fixed arrays) stay `MIR_LEAF_I64` and are cast where they are read. Use `emit_leaf_as`, `emit_define_leaf`, `emit_define_offset` and `emit_alloc`; never print `i64 %v<n>` for a value that can be a MIR `ptr`. Indirect callees (closure functions, vtable thunks, block drop and clone) take their first argument as `ptr`.

Verified (callgrind, spike `vec.ms`): a record of `ptr` fields kept behind `var` now stays in registers, 286M to 254M instructions.

Measured side effects, each traced with the bundled LLVM 23 (`opt` 18 gives other IR; do not trust it), once slots stop escaping and are promoted before the loop passes:

- guard-strcmp +33%: `==` on strings was followed by an unwinding check, because `msrt_string_eq` was not declared a leaf. The check held a register and a compare result across the inlined fast path. Fixed: both string comparison externs are leaves (`string_order` in `lower_expr.c`); strcmp is now 23% under the old count.
- lz +7% and guard-iterchain +2.5%: gone once the emitter states that the unwinding flag is clear (see `the-unwinding-flag-is-clear-in-normal-code.md`); lz is 2.9% under the old count, iterchain 17.7% under.
- guard-resultvar, now +1.0%: a wide alternative built in a cell writes only its case's leaves (`emit_wide_alt_inline`), so the other bytes of the cell are the previous iteration's and are carried round the loop as phis, which blocks jump threading on the tag. Open. Tried and rejected: storing `undef` to the unused leaves (InstCombine deletes the stores before inlining), `llvm.lifetime.start` (promotion ignores it), zero stores (resultvar +9%, cleanup +6%).

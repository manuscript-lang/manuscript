[Wiki](../index.md) › [Compiler and build](index.md)

# A family of MIR ops is one op with a kind immediate

Verified: ops that share arity, effects and immediate kind are one op whose `MI_KIND` immediate names the member: `fbin`, `fun`, `shift`, `bitcount`, `cast` (`mir_ops.def`; member lists are the `MIR_*_LIST` macros in `mir.h`). Names, verifier ranges, backend tables and constant folding index by the kind, so adding a member is one list entry plus one row per table. Checked arithmetic, list ops, drops, alts and calls stay separate: their effects or arity differ per member, and `mir_op_info` is keyed by op alone, so merging them would make effects depend on the immediate.

Apply when: adding a scalar op or considering a merge of two ops.
Evidence: [mir.h](../../../src/compiler/mir/mir.h), [mir_ops.def](../../../src/compiler/mir/mir_ops.def), [core-mir-ops proposal](../../proposals/core-mir-ops.md) (why checked arithmetic was not merged).
Verify: optimized LLVM IR of `bench/perf/*/ms/src/main.ms` is byte-identical before and after a merge.

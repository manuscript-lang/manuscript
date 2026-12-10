# MIR Op Families: Integer Arithmetic as Two Ops

* Status: **Implemented in this PR** (reviewed by an independent skeptical reviewer; see Evidence)
* Authors: [Chinmay](https://github.com/chinmaymk) (direction), Claude (draft)
* Extends: [core-mir-ops.md](core-mir-ops.md) (its non-goal "collapse `IAddChk..URemChk`" is reversed here, with the pattern risk handled below)

## Summary

- Problem: after the `fbin`, `shift`, `cast`, `scope`, `const`, `lit`, `leaf`, `release` and `call` folds, 19 integer arithmetic ops (`iadd`, `isub`, `imul`, `and`, `or`, `xor`, `umulhi`, `sdiv`, `srem` and ten checked ones) are still separate rows. Each pass and both backends list them one by one.
- Change: two ops. `ibin` (no effects) carries a `MirIBin` kind in `MI_KIND`; `ibin.chk` (faults) carries a `MirIChk` kind. MIR goes from 98 to 81 ops.
- Constraint: no change to emitted code, no change to optimizer decisions, LLVM and Cranelift keep sharing every decision.

## Motivation

- `mir_op_info[op]` is keyed by op alone, so members may share a row only when arity, effects and result agree. All nine `ibin` members have no effects and two integer operands; all ten checked members fault and take two integer operands.
- The earlier proposal rejected this fold because passes compare `inst->op == MOP_IAddChk` in hundreds of places. That risk is real; the design below removes it instead of rewriting each pass.

## Design

```c
// mir.h: family names stay usable as MirOp values, past MOP_COUNT, never stored in an instruction.
MOP_IAdd = MOP_COUNT, MOP_ISub, ..., MOP_IAddChk, ..., MOP_URemChk

MirOp mir_key(const MirInst *inst);      // ibin kind k -> MOP_IAdd + k; ibin.chk kind k -> MOP_IAddChk + k; else the op
void  mir_set_op(MirInst *inst, MirOp op, MirImm imm); // splits a family name into op + kind
```

- `mir_inst` and `sf_set_op` call `mir_set_op`, so every builder that takes a `MirOp` keeps working with `MOP_IAdd` and friends.
- Comparisons and `switch` statements use `mir_key(inst)`; the case labels keep their names. Code that stores an op (`SfVal`, `RgEdit`) stores the key.
- `mir_op_info` is only indexed with real ops; `mir_key_effects` answers for a key.
- Verifier: `ibin` and `ibin.chk` check the kind range, then use one rule per kind (`and`, `or`, `xor` also take bools).
- MIR text prints `ibin.add %a, %b` and `ibin.chk.uadd %a, %b`.

## Touched components

- `mir/`: `mir_ops.def` (19 rows become 2), `mir.h` (kind lists, enums, `mir_key`, `mir_set_op`, `mir_key_effects`), `mir_module.c` (`mir_inst`, kind names), `mir_verify_types.c` (kind rules), `mir_expand.c` (`chk_to_wrap`, `continuations`), `mir_print.c` (kind suffix).
- `opt/`: `opt_simplify_fold.c`, `opt_simplify.c`, `opt_range*.c`, `opt_fuse.c`, `opt_strfast.c`, `opt_strfuse.c`, `opt_sortgen.c`, `opt_pipeline.c` (`opt_op_commutative` now takes the instruction).
- `emit/` and `emit_cl/`: the `BINARIES` and overflow tables compare against `mir_key`, so one table row per member serves each backend. Neither backend gained a new case.
- `lower/`: unchanged call sites; they pass `MOP_IAddChk` and friends to the same builders.

## Acceptance cases

- `x % 2 == 0` still becomes `x & 1 == 0` (`opt_simplify_fold.c`, the case that regressed first).
- An unsigned subtraction guarded by a compare is still proved safe and loses its check (`emit-unsigned-sub-after-compare`).
- `i += 1` in a counted loop is still recognised as the counter step by `opt_fuse.c` and `opt_strfuse.c`.
- With checks off, `iadd.chk` still becomes a wrapping `iadd` (`mir_expand` `chk_to_wrap`).
- Both goldens that print MIR (`emit-counted-append-unchecked`, `emit-unsigned-sub-after-compare`) change only in op names.

## Alternatives

- Keep 19 ops: every list of arithmetic ops is repeated in the verifier, printer, optimizer and both backends.
- A `flags` field on `MirInst` (the first proposal's idea): grows every instruction, needs new plumbing in the codec and hashing.
- Rewrite each pass to take (op, kind) pairs: ~300 edits that each change meaning; the key keeps the diff mechanical.

## Risks and checks

- Stored ops: any place that saved `inst->op` and later compared it with a family name would silently stop matching. Found and fixed during this change: `sf_set_def` in `opt_simplify_fold.c` (the `x % 2 == 0` rewrite to `and` stopped firing; the IR comparison below caught it).
- Switches on a bare `op` variable: grep for `case MOP_<member>` and `== MOP_<member>`; every remaining one is a key comparison.
- Cache keys hash `imm.a`, so two kinds of the same op stay distinct.

## Evidence

- `ctest --preset ci`, `make conform` (5951 fixtures), `lint`, `repo-check` pass.
- Optimized LLVM IR, normalized for hashes and numbering, is identical to the previous commit on 7 benchmarks and 80 `tests/lang` programs.
- Do-nothing case: 19 rows and their per-op boilerplate stay; the cost is the next arithmetic op needing a row in about ten tables.

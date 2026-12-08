# Self-hosted MIR: locals become SSA values

* Status: **Proposed** (2026-12-07, main at `6555dda2`); skeptical review: found the stage 1 encoding and LLVM phi emission under-specified and the benefit unmeasured; revised below, stage 0 added
* Authors: [Chinmay](https://github.com/chinmaymk), Claude
* Implementation: not yet implemented
* Direction: Chinmay, 2026-12-07: MIR not being SSA "seems like a miss"; match or improve on C's MIR (`src/compiler/mir/mir.h`: SSA, joins use block parameters).

## Summary

- Problem: the self-hosted MIR keeps every local in a memory slot (`MOP_LOCAL_LOAD`/`MOP_LOCAL_STORE`). Only LLVM's `mem2reg` repairs that, so Cranelift (Debug) and our own passes see slots.
- Change: add block parameters to MIR, then a promotion pass that turns eligible locals into SSA values before any other pass runs.
- Decision requested: approve the three stages below.

## Motivation

- Verified: `tools/ms1/mir/src/mir.ms` has no block parameters; `MirBlock` is `insts` plus `term`, and `MOP_JMP`/`MOP_BRIF` carry only targets. Lowering emits about 300 local-slot instructions in `lower.ms` (`MOP_LOCAL_LOAD`, `MOP_LOCAL_STORE`, `MOP_LOCAL_ADDR`, `MOP_DROP a=local`).
- Verified: `tools/ms1/opt/src/forward.ms` forwards a store to a load only inside one block. Nothing sees what a local holds across a join, so the C passes that rely on SSA (`opt_copyelim*`, `opt_fieldload`, `opt_lastuse*`, `opt_exit_drops`, `opt_ifconv`, `opt_range_*`) have no direct port.
- Verified: `emit_cl.ms` works around slots with peepholes (`compute_borrow_loads`, `compute_sret_elision`, `compute_ssa_slots`). Most concern aggregates and params and stay after stage 2.
- Hypothesis, measured in stage 0: Cranelift does not promote slots, so Debug code spends loads and stores on every scalar local. The 3x op count against C's MIR is a coordinator report, not yet reproduced here.
- Non-goal: Release speed. LLVM already promotes; the target is that it sees the same IR as before, with fewer allocas.

## Detailed design

### Stage 0: measure, and cost the baseline

- Count scalar slot loads and stores in Cranelift output on `bench/perf` programs, and the Debug run time against C `ms`.
- Prototype the runner-up (global store/load forwarding on non-address-taken scalars, built on `collect_addr_taken` in `forward.ms`). Go on to stage 1 only if it recovers clearly less of the gap, or leaves the C passes without a port.

### Stage 1: block parameters (no behavior change)

- New op `MOP_BLOCK_PARAM` (`a` = parameter index, `ty` = its type). A block's parameters are its first `insts`, so a parameter is an ordinary value id and every pass that walks `insts` already sees it. `MirBlock` gains no field.
- Edge arguments live in `MirFunc.edge_args`, keyed by terminator id times two (plus one for a branch's else edge); an edge not in the map passes nothing. A side table keeps every `extra` record and every producer of `MOP_JMP`/`MOP_BRIF` as it is, and a terminator keeps its key when a pass moves or merges its block. Readers use `edge_args_of`, `term_targets` and `block_param_count` (`mir.ms`).
- The entry block has no block parameters. A function parameter stays `MOP_LOCAL_LOAD` of local `0..param_count` until promotion rewrites it to a new `MOP_PARAM` (`a` = index) in the entry block.
- New `MOP_UNDEF` (`ty`): the value of a local on a path where nothing was stored. Drop flags guard every read of such a value.
- Operand walkers: `operands.ms` and `ops.ms` (`rewrite_inst_operands`) cover edge arguments, so substitution, DCE liveness, inlining and block merging see them. Passes that renumber or delete blocks (`dce.ms`, `inline.ms`, `fuse.ms`, `unwind.ms`, `drop_glue.ms`, `depth.ms`, `range.ms`, whose run_block and build_frame read local loads and stores and change when PR 8357 lands) keep the argument lists in step with the target's parameters.
- Verifier (`verify.ms`, runs in every build): argument count and types equal the target's parameters; every use is dominated by its definition (dominators by Cooper-Harvey-Kennedy, one pass per function); block parameters come first in a block.
- LLVM: `phi` per parameter at the head of the block, incoming value per predecessor edge. Cranelift: `ms_cl_jump`/`ms_cl_brif` already take argument lists (`emit_cl.ms` passes `empty` today); declare block params when a block is created.
- The passes that rewrite a terminator (`dce.ms` threading and merging, `inline.ms`, `forward.ms` branch folding) copy, remap and drop edge arguments with it; the operand walkers in `ops.ms` and `operands.ms` see them as uses. `fuse.ms` is audited when stage 2 first produces parameters.
- A block parameter is not removable or movable like a pure value: DCE keeps it while its block lives, and the verifier rejects one that is not leading.
- LLVM: one MIR block can emit several LLVM blocks (`%se_call`, `%sc_fast`, `ms_loc_N`). The emitter records the current LLVM label per MIR block at each `br`, and the `phi` names that label, never `%bbN`. Cranelift enters blocks in index order, so it emits blocks in reverse post-order and seals each block when its predecessors are emitted.
- Test: hand-built MIR with a loop and a diamond, run through both backends in `emit_test.ms` and `emit_cl_test.ms`; verifier rejects a bad arity and a use that is not dominated.

### Stage 2: promote scalar locals (`tools/ms1/mir/src/ssa.ms`)

- Runs after lowering and drop glue, before `optimize_mir`, in all builds. `insert_stack_checks` (`depth.ms`) runs after the optimizer and emits `LOCAL_LOAD`/`LOCAL_ADDR` of params and a frame slot; it must emit SSA values (`MOP_PARAM`) or run before promotion. Decide in stage 2 and record it here.
- `MOP_UNDEF` reads: the verifier requires each use of a value that may be `UNDEF` to be guarded by the drop flag it was made for; otherwise promotion keeps the slot.
- A local is eligible when each use is `LOCAL_LOAD`, `LOCAL_STORE`, or `MOP_DROP` reading it; its type is a scalar the backends keep in a register (`is_scalar_ty` in `emit_cl/src/cl_abi.ms` becomes one shared predicate in `mir`, checked against every type id range); it is not `local_is_ptr`, not `param_is_var`, and never an operand of `LOCAL_ADDR`, `FIELD_SET`, `LIST_*` or `MAP_*` with `a` = local. The test is on the local's type as well as the op. Drop flags (`Bool` locals) qualify, so `drop.if flag` becomes a branch on an SSA value.
- `MOP_DROP a=local` of a promoted local becomes `MOP_DROP_VAL` (`a` = value, `b` = flag value or none). Same effect, no slot. It needs its own case in `ops.ms` remap, `operands.ms`, the unwinding-site test and DCE liveness.
- Algorithm: dominator tree, dominance frontiers, then phi placement only where the local is live-in (pruned SSA), then one renaming walk. Pruning is required: the earlier builder (`ssa-builder-long-lived-vars.md`) was quadratic when many variables crossed many joins with trivial parameters. Trivial parameters (all arguments equal) are removed in the same walk.
- Locals that fail the test stay slots; both backends keep today's slot path. Nothing is special-cased by name or by shape.
- The emit-time scalar-slot peepholes are deleted once this lands, and `forward.ms` loses its in-block store-to-load forwarding (promotion subsumes it).

### Stage 3: records as values (scalar replacement)

Decision (replaces the earlier plan to give records block parameters): a record whose fields are all register types is split into one scalar local per field, then stage 2 promotes those locals. No aggregate ever crosses a block edge, so neither backend needs a new meaning for an aggregate block parameter (Cranelift holds a record as a pointer to memory, which made that plan costly).

- The pass lives in `tools/ms1/opt/src/sroa.ms` and runs in `promote_module_locals` before `promote_locals` (stage 2, `tools/ms1/opt/src/ssa.ms`). It reads field types and flags from `MirModule.structs`.
- Eligibility is fail-closed: a use not listed below disqualifies the local. The record must satisfy `type_needs_drop == false` (that is what makes a copy equal a move) and have at least one field, every field `is_register_ty` (so no void, string, nested record, list or enum field), no `field_is_ptr` or `field_looks` field, and none of `is_iface`, `is_word`, `is_foreign`, `c_struct`, or a `close_fn`. The local is not `local_is_ptr`, not `param_is_var`, and not a parameter (a by-value record parameter stays a slot in this stage).
- Allowed uses of the local `l`: `LOCAL_STORE l, v` where `v` has the record type exactly; `LOCAL_LOAD l` of the record type exactly; `LOCAL_ADDR l` whose every user is a `FIELD_ADDR` (as its base operand) with a constant field index, whose every user is `PTR_LOAD` (pointer operand) or `PTR_STORE` with the address as the pointer operand `a`, never as the stored value `b`. Any other op naming `l`, including `MOP_DROP`, `FIELD_SET`, `LIST_*` and `MAP_*`, disqualifies.
- Rewrite: such a `PTR_LOAD`/`PTR_STORE` becomes a `LOCAL_LOAD`/`LOCAL_STORE` of the field local. A whole `LOCAL_STORE` of a `STRUCT_INIT` value stores each operand to its field local; a whole store of any other value stores `FIELD_GET`s of it. A whole `LOCAL_LOAD` that only `FIELD_GET`s use is replaced by loads of the fields they read, made at the load so each read sees the value the record had then; any other use of a whole load rebuilds the record with a `STRUCT_INIT` of field loads. A field read before any store reads zero, as for any promoted local.
- Order: split, promote, then the existing forwarding and dead-code passes. Rebuilding at a whole use costs one record allocation per use, as copying the slot did; rebuilding at each field read cost 1.8x on the particles kernel in Debug (no optimizer there to fold `FIELD_GET` of `STRUCT_INIT`), which is why field reads never go through a rebuilt record.
- The field locals are ordinary locals, so stage 2 turns them into values. The pass reads the field types from `MirModule.structs`, so it runs in `promote_module_locals` ahead of promotion.
- Lists and maps (`LIST_APPEND`, `LIST_SET`, `MAP_SET` and the others) keep their in-place forms: their values own heap data, and a value form needs ownership rules the optimizer thread has not settled. They are not part of this stage.
- Out of scope: strings, records that own heap data and by-value record parameters stay slots. Stage 0 gains a count of record-local loads and stores in the Cranelift output of life, nbody and particles; widening waits on it.
- Considered: extend `forward.ms` to track `FIELD_ADDR` loads and stores per field. It needs no new rewrite but gives no SSA values across joins, so the optimizer ports could not use it.
- Out of scope here: the optimizer ports (`Port the missing optimizer passes` thread).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/mir/src/mir.ms`, `print.ms`, `verify.ms`, `operands.ms` | new ops, edge arguments, SSA verifier | `mir_test.ms`, `display_test.ms` |
| `tools/ms1/mir/src/ssa.ms` (new) | promotion | `ssa_test.ms`: diamond, loop, nested loop, flag-guarded drop, not-eligible cases |
| `tools/ms1/opt/src/*.ms` | edge arguments in rewriting and renumbering | `opt_test.ms` |
| `tools/ms1/emit/src/emit_llvm.ms`, `tools/ms1/emit_cl/src/*.ms` | `phi` and block params; `MOP_PARAM`, `MOP_UNDEF`, `MOP_DROP_VAL` | `emit_test.ms`, `emit_cl_test.ms`, `make conform` on both backends |

## Alternatives considered

- Do nothing: LLVM stays correct and fast; Cranelift keeps its slots, and each C pass needs a slot-flow analysis of its own. Rejected: that analysis is SSA construction done repeatedly.
- Cross-block slot forwarding as an analysis, no IR change: fixes the reads but not Cranelift code, and each pass re-runs the dataflow. Runner-up if stage 1 proves too invasive.
- Phi instructions instead of block parameters: no change to terminators, but each phi needs per-predecessor operands kept in step when blocks move. Block parameters are what C's MIR uses, so they keep ports one-to-one.
- Build SSA in lowering (Braun-style) instead of a pass: touches the 8k-line `lower.ms` at about 300 sites. A pass keeps lowering simple and is testable alone.

## Stages

1. Block parameters: ships with a hand-built MIR test on both backends; lowering output unchanged.
2. Promotion of scalar locals: measure MIR op count, Debug and Release compile time, run time (`bench/perf`), against C `ms`; add a dated result page.
3. Value forms and aggregates: one PR per op family.

## Open questions

- None that change the language. Measurement may show stage 3 is not worth it for lists; then those locals stay slots by the eligibility rule.

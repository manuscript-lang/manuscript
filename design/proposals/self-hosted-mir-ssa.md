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

- Verified: `compiler/mir/src/mir.ms` has no block parameters; `MirBlock` is `insts` plus `term`, and `MOP_JMP`/`MOP_BRIF` carry only targets. Lowering emits about 300 local-slot instructions in `lower.ms` (`MOP_LOCAL_LOAD`, `MOP_LOCAL_STORE`, `MOP_LOCAL_ADDR`, `MOP_DROP a=local`).
- Verified: `compiler/opt/src/forward.ms` forwards a store to a load only inside one block. Nothing sees what a local holds across a join, so the C passes that rely on SSA (`opt_copyelim*`, `opt_fieldload`, `opt_lastuse*`, `opt_exit_drops`, `opt_ifconv`, `opt_range_*`) have no direct port.
- Verified: `emit_cl.ms` works around slots with peepholes (`compute_borrow_loads`, `compute_sret_elision`, `compute_ssa_slots`). Most concern aggregates and params and stay after stage 2.
- Hypothesis, measured in stage 0: Cranelift does not promote slots, so Debug code spends loads and stores on every scalar local. The 3x op count against C's MIR is a coordinator report, not yet reproduced here.
- Non-goal: Release speed. LLVM already promotes; the target is that it sees the same IR as before, with fewer allocas.

## Detailed design

### Stage 0: measure, and cost the baseline

- Count scalar slot loads and stores in Cranelift output on `bench/perf` programs, and the Debug run time against C `ms`.
- Prototype the runner-up (global store/load forwarding on non-address-taken scalars, built on `collect_addr_taken` in `forward.ms`). Go on to stage 1 only if it recovers clearly less of the gap, or leaves the C passes without a port.

### Stage 1: block parameters (no behavior change)

- New op `MOP_BLOCK_PARAM` (`a` = parameter index, `ty` = its type). A block's parameters are its first `insts`, so a parameter is an ordinary value id and every pass that walks `insts` already sees it. `MirBlock` gains no field.
- `MOP_JMP`: `b` = `extra` index of `[argc, arg0, ...]`, or 0 for none (`extra[0]` is reserved the first time any edge has arguments, as `ops[0]` is for `MIR_NONE`). `MOP_BRIF`: its `extra` record `[then, else]` grows to `[then, else, then_argc, else_argc, then args..., else args...]`; a record of two words means no arguments.
- The entry block has no block parameters. A function parameter stays `MOP_LOCAL_LOAD` of local `0..param_count` until promotion rewrites it to a new `MOP_PARAM` (`a` = index) in the entry block.
- New `MOP_UNDEF` (`ty`): the value of a local on a path where nothing was stored. Drop flags guard every read of such a value.
- Operand walkers: `operands.ms` and `ops.ms` (`rewrite_inst_operands`) cover edge arguments, so substitution, DCE liveness, inlining and block merging see them. Passes that renumber or delete blocks (`dce.ms`, `inline.ms`, `fuse.ms`, `unwind.ms`, `drop_glue.ms`, `depth.ms`, `range.ms`, whose run_block and build_frame read local loads and stores and change when PR 8357 lands) keep the argument lists in step with the target's parameters.
- Verifier (`verify.ms`, runs in every build): argument count and types equal the target's parameters; every use is dominated by its definition (dominators by Cooper-Harvey-Kennedy, one pass per function); block parameters come first in a block.
- LLVM: `phi` per parameter at the head of the block, incoming value per predecessor edge. Cranelift: `ms_cl_jump`/`ms_cl_brif` already take argument lists (`emit_cl.ms` passes `empty` today); declare block params when a block is created.
- Edge arguments sit in `extra`, so every pass that decodes a terminator by hand (`dce.ms` jump threading and merging, `inline.ms`, `fuse.ms`, `unwind.ms`, `ops.ms`) must copy, remap and drop them with the terminator. One shared helper `edge_args(f, term)` and `set_edge(f, term, target, args)` replaces the hand-decoding; the stage converts every site (about 225 mentions). `compute_borrow_loads` counts every `extra` word as a use; it must skip edge records.
- A block parameter is not removable or movable like a pure value: DCE keeps it while its block lives, and the verifier rejects one that is not leading.
- LLVM: one MIR block can emit several LLVM blocks (`%se_call`, `%sc_fast`, `ms_loc_N`). The emitter records the current LLVM label per MIR block at each `br`, and the `phi` names that label, never `%bbN`. Cranelift enters blocks in index order, so it emits blocks in reverse post-order and seals each block when its predecessors are emitted.
- Test: hand-built MIR with a loop and a diamond, run through both backends in `emit_test.ms` and `emit_cl_test.ms`; verifier rejects a bad arity and a use that is not dominated.

### Stage 2: promote scalar locals (`compiler/mir/src/ssa.ms`)

- Runs after lowering and drop glue, before `optimize_mir`, in all builds. `insert_stack_checks` (`depth.ms`) runs after the optimizer and emits `LOCAL_LOAD`/`LOCAL_ADDR` of params and a frame slot; it must emit SSA values (`MOP_PARAM`) or run before promotion. Decide in stage 2 and record it here.
- `MOP_UNDEF` reads: the verifier requires each use of a value that may be `UNDEF` to be guarded by the drop flag it was made for; otherwise promotion keeps the slot.
- A local is eligible when each use is `LOCAL_LOAD`, `LOCAL_STORE`, or `MOP_DROP` reading it; its type is a scalar the backends keep in a register (`is_scalar_ty` in `emit_cl/src/cl_abi.ms` becomes one shared predicate in `mir`, checked against every type id range); it is not `local_is_ptr`, not `param_is_var`, and never an operand of `LOCAL_ADDR`, `FIELD_SET`, `LIST_*` or `MAP_*` with `a` = local. The test is on the local's type as well as the op. Drop flags (`Bool` locals) qualify, so `drop.if flag` becomes a branch on an SSA value.
- `MOP_DROP a=local` of a promoted local becomes `MOP_DROP_VAL` (`a` = value, `b` = flag value or none). Same effect, no slot. It needs its own case in `ops.ms` remap, `operands.ms`, the unwinding-site test and DCE liveness.
- Algorithm: dominator tree, dominance frontiers, then phi placement only where the local is live-in (pruned SSA), then one renaming walk. Pruning is required: the earlier builder (`ssa-builder-long-lived-vars.md`) was quadratic when many variables crossed many joins with trivial parameters. Trivial parameters (all arguments equal) are removed in the same walk.
- Locals that fail the test stay slots; both backends keep today's slot path. Nothing is special-cased by name or by shape.
- The emit-time scalar-slot peepholes are deleted once this lands, and `forward.ms` loses its in-block store-to-load forwarding (promotion subsumes it).

### Stage 3: aggregates and in-place ops

- Give `FIELD_SET`, `LIST_APPEND`, `LIST_SET`, `LIST_POP`, `LIST_CLEAR`, `LIST_EXTEND`, `MAP_SET`, `MAP_CLEAR` value forms (value in, new value out), as C's `ListPush` and `TypeSet` do. This matches the wiki lesson that append works on a copy of the header.
- Promote strings, records and lists once a block parameter of that type has one defined meaning in both backends: Cranelift holds such a value as a pointer to memory, so an edge argument must copy into a cell owned by the receiving block. Decide with the "local struct field read" op (tooling thread) so it takes a value operand, not a local id.
- Out of scope here: the optimizer ports (`Port the missing optimizer passes` thread). They start after stage 2.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/mir/src/mir.ms`, `print.ms`, `verify.ms`, `operands.ms` | new ops, edge arguments, SSA verifier | `mir_test.ms`, `display_test.ms` |
| `compiler/mir/src/ssa.ms` (new) | promotion | `ssa_test.ms`: diamond, loop, nested loop, flag-guarded drop, not-eligible cases |
| `compiler/opt/src/*.ms` | edge arguments in rewriting and renumbering | `opt_test.ms` |
| `compiler/emit/src/emit_llvm.ms`, `compiler/emit_cl/src/*.ms` | `phi` and block params; `MOP_PARAM`, `MOP_UNDEF`, `MOP_DROP_VAL` | `emit_test.ms`, `emit_cl_test.ms`, `make conform` on both backends |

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

# Drops in the self-hosted compiler

* Status: **Proposed, revision 2** (2026-12-02). Revision 1 chose runtime flags and scope stacks; the owner asked for the control-flow-graph (CFG) design, which this revision describes. Nothing in it is built yet.
* Authors: Claude
* Implementation: the flag-based string drops on PR #7687 are the throwaway first cut; this design replaces them.
* Supersedes / Extracted from: stage 2 of `self-hosting.md` (`leak_check` gate)

## Summary

- Problem: ms1 never frees anything, so a program it builds uses about 4x the memory of C `ms` (74 vs 18 MB to check one file).
- Change: a pass over the MIR CFG finds where each owned value is handed on, computes per program point whether each owner is owned, moved or maybe moved, and puts each drop on the edge where its owner dies. A runtime flag exists only where the state is "maybe moved".
- Decision requested: approve this design before any code; the coordinator checks it against the plan.

## Motivation

Every owned temporary, local and overwritten value leaks. `compiler/own` computes the checker facts (`moves`, `roots`) but they are per-node and too coarse to place drops. C `ms` places drops with a move-state dataflow over its SSA MIR (`mir_elab*.c`); ms1's MIR keeps locals in memory (`LOCAL_LOAD` / `LOCAL_STORE`), so the same idea must run over locals and blocks. The first cut in #7687 hand-listed the places a value is handed on (a block value, `ok(...)`, a closure capture) and added a safety net that cancels any owner whose value something else keeps. Both are patches: each missed case is a crash or a leak.

## Proposed solution

```ms
fn load(path String) String! {
	text := read(path)?       // owner: Owned
	if text.is_empty() { return error(Error("empty")) }   // edge exit: drop(text)
	return ok(text)           // consuming use: Moved; no drop on this exit
}
```

A new pass `compiler/mir/src/drops.ms` runs after lowering and before `opt`, behind the same off switch.

## Detailed design

- **Owner set:** a local of an owned type (first slice: String) that is stored a fresh owned value (a call result of a non-borrowing function, `clone`, concat, slice, join, ...), plus parameters taken by `move`. The same machinery covers a fresh owned SSA value that is never stored (a temporary): it is an owner defined at its instruction.
- **Uses, from the MIR itself:** each use of an owner (`LOCAL_LOAD` of its local, or the value for a temporary) is read-only or consuming. The table lives in `operands.ms`: read-only for string queries and for calls whose parameter is borrowed; consuming for a store into a field, list, map or other local, a `move` argument, `ret`, `RES_OK` / `RES_ERR`, a closure environment, and anything unlisted. A load that feeds a view binding (`t := s`) is a read; the checker's `roots` say which owner `t` names, so `t`'s uses count as uses of `s`.
- **State:** a forward dataflow over blocks with the lattice `Unset < Owned`, `Moved`, `Maybe` (join of Owned and Moved). A consuming use of an Owned owner makes it Moved; a store of a fresh value makes it Owned, and drops the old value first when the state was Owned (the overwrite drop) or when Maybe, under its flag.
- **Liveness:** a backward dataflow over the same blocks says whether an owner or any view rooted at it is read later. A drop goes at the earliest point where the state is Owned and the owner is dead: after its last read inside a block, or on the edge into a successor where it is dead (so loop bodies free per iteration). Function exits drop every Owned owner; a `Maybe` owner drops under its flag.
- **Flags:** a flag local is created only for an owner that is Maybe at some drop point. Each consuming use clears it, each store sets it; straight-line owners get no flag.
- **Edges:** dropping on a critical edge splits it with a new block. Branches, `?`, loops, `break`, `continue` and early `return` need no special case: they are edges.
- **Partial moves, closures, match bindings:** a move out of a field or element drops the owner's other owned fields at the move and ends tracking; a closure that captures an owner consumes it; a pattern binding is a view of the scrutinee root. Slice 1 treats these as consuming uses (leak, never early free); slice 3 refines them.
- **Resources:** a `close` that the HIR marks as already done after a move is skipped by the pass (coordinator note, #7738 BigInt values join the owned types in the type slice).
- **Types:** slice 1 is String. Later slices add lists, maps, records, enums and BigInt through `shape.ms`: custom descriptors with drop and copy glue, so one drop call frees a whole value.
- **Off switch:** `MS_DROPS=1` until the gate below passes; the Debug path keeps it off until `emit_cl` lowers `MOP_DROP`.

## Fit with the language

One owner per value; the drop runs once where the owner dies; `move` hands it on. No refcount, no hidden copy.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/mir` | `drops.ms` (dataflow, placement), `operands.ms` use table, remove scope stack from `lower.ms` | `mir_test.ms`: straight line, branch, loop, early return, overwrite, partial join |
| `compiler/own` | `roots` (views) and `moves` facts stay as inputs | `own_test.ms` |
| `compiler/emit` | `MOP_DROP` with optional flag, glue and descriptors in later slices | `emit_test.ms`, ms1-built programs under valgrind |
| `tools/leak-check.ms` | run the corpus with ms1-built programs | zero live blocks |

## Compatibility

No user-visible change. A drop that runs twice or too early is a crash, so every slice runs the three-stage bootstrap (ms2 equals ms3) and the leak corpus, and keeps the switch off until both pass.

## Alternatives considered

- **Do nothing:** ms1 stays at 4x memory and fails `leak_check`.
- **Runtime flags and scope stacks (revision 1):** simple, but every handed-on case is hand-listed and a miss crashes; the placement is not computed from the graph.
- **Port C's SSA dataflow:** needs SSA MIR (about 2500 lines); this design reaches the same placement over memory locals with a flag only where a join demands it.
- **Arena per compile:** hides the leaks and does not fix long-running programs.

## Stages

1. `drops.ms` for String on one function at a time behind the switch, replacing the #7687 scope stack; mir tests above; bootstrap unchanged with the switch off.
2. Switch on for the compiler's own build: ms2 equals ms3 and the leak count is zero for strings; measure memory against C.
3. Lists, maps, records, enums, BigInt: glue and descriptors; match bindings, closures, partial moves.
4. Switch on by default for LLVM; Debug follows when `emit_cl` lowers `MOP_DROP`.

## Future directions

Share the dataflow with `emit_cl`; remove flags where a join can be split instead.

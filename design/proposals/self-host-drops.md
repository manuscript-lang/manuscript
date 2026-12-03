# Drops in the self-hosted compiler

* Status: **Accepted, revision 4** (2026-12-02). Revision 1 chose runtime flags and scope stacks; revision 2 ran dataflow over MIR; revision 3 proposed a separate `compiler/flow` package. Independent skeptical review showed `compiler/own/src/check.ms` (2,242 lines) already runs the HIR forward dataflow tracking `state`, `root`, `views`, `scope`, `last_use`, `needs_drop_flag`, `overwrite_drops`, `exit_drops`, and `moved_before_scope_close`, and `compiler/cli/src/main.ms` discards `own.funcs` before `lower_hir`. Revision 4 extends `FnOwnFacts` in `compiler/own` directly and feeds it to `compiler/mir` without adding a duplicate package.
* Authors: Claude, Antigravity
* Implementation: in progress (replacing dead `compiler/mir/src/drops.ms`).
* Supersedes / Extracted from: stage 2 of `self-hosting.md` (`leak_check` gate)

## Summary

- Problem: ms1 never frees anything, so a program it builds uses about 4x the memory of C `ms` (74 vs 18 MB to check one file).
- Change: extend `compiler/own`'s `FnOwnFacts` (`move_nodes`, `skip_closes`, `cond_closes`, `owner_locals`, block/return/break/continue `exit_drops`) and pass `OwnResult` into `lower_hir_with_own`, emitting `MOP_DROP` plus real `%MsTypeDesc` drop/copy glue in `emit` and `emit_cl`.
- Decision: accepted after skeptical review; no new `compiler/flow` package needed.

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

The drops come out of the same analysis that rejects use after move; nothing is re-derived in MIR.

## Detailed design

### The shared layer (`compiler/flow`, built by the ownership thread)

Drops consume it; they do not add a second analysis. Interface:

- `flow.build(hir, func)` returns a `Flow`: blocks of events, and interned places (a local plus a field path).
- Events: `Def(place)`, `Use(place, read|move|borrow|mutate)`, `Call(modes)`, `ScopeEnd(local)`, `Return`, closure capture.
- Facts: `state_at(event, place)` is `uninit`, `live`, `moved` or `maybe_moved`; `scope_end_needs_drop(event)` says definitely live or maybe moved (flag needed); `live_after(event, place)`.
- HIR marks compiler temporaries per local with a kind enum, not by name prefix.
- Flow never emits MIR. Drops and flags are decided from these facts and emitted by lowering.

### Drops on top of it

- **Owners:** a place of an owned type that a `Def` stores a fresh value into, and parameters taken by `move`. A fresh temporary is a place defined and consumed in one statement.
- **State and placement:** a `Move` makes an Owned place Moved; a `Def` or `Overwrite` makes it Owned and drops the old value first when it was Owned (under its flag when Maybe). A drop goes at the earliest operation or edge where the place is Owned and dead, so loop bodies free per iteration; exits drop what is still Owned. Branches, `?`, loops and early returns are edges, so they need no special case.
- **Views:** a binding that only views (the checker's `roots`) is a `Read` of its root, so the root stays live while the view is.
- **Flags:** a flag local exists only for a place that is `Maybe` at a drop; each `Move` clears it, each `Def` sets it.
- **Partial moves, closures, match bindings:** a `Move` of a field drops the other owned fields at that point; a closure that captures a place `Move`s it; a pattern binding views the scrutinee. Slice 1 treats unsure cases as `Move` (a leak, never an early free); slice 3 refines them.
- **Lowering:** `lower.ms` reads `drops_at` and `edge_drops` and emits `MOP_DROP` plus flag stores. It has no scope stack and no move table of its own.
- **Resources:** a `close` the HIR marks as already done after a move is skipped; BigInt (#7738) joins the owned types in the type slice.
- **Types:** slice 1 is String. Later slices add lists, maps, records, enums and BigInt through `shape.ms`: custom descriptors with drop and copy glue, so one drop call frees a whole value.
- **Off switch:** `MS_DROPS=1` until the gate below passes; the Debug path keeps it off until `emit_cl` lowers `MOP_DROP`.

## Fit with the language

One owner per value; the drop runs once where the owner dies; `move` hands it on. No refcount, no hidden copy.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/flow` (ownership thread) | CFG, events, move-state and liveness facts | `flow_test.ms` |
| `compiler/own` | diagnostics read flow facts (ownership thread) | `own_test.ms` |
| `compiler/mir` | drop consumer: picks drop points and flags from flow facts, `lower.ms` emits them; the #7687 scope stack and seal are deleted | `mir_test.ms` |
| `compiler/emit` | `MOP_DROP` with optional flag, glue and descriptors in later slices | `emit_test.ms`, ms1-built programs under valgrind |
| `tools/leak-check.ms` | run the corpus with ms1-built programs | zero live blocks |

## Compatibility

No user-visible change. A drop that runs twice or too early is a crash, so every slice runs the three-stage bootstrap (ms2 equals ms3) and the leak corpus, and keeps the switch off until both pass.

## Alternatives considered

- **Do nothing:** ms1 stays at 4x memory and fails `leak_check`.
- **Runtime flags and scope stacks (revision 1):** simple, but every handed-on case is hand-listed and a miss crashes; the placement is not computed from the graph.
- **Dataflow over MIR (revision 2):** a second analysis that re-derives moves from MIR uses; it would drift from `own`.
- **Port C's SSA dataflow:** needs SSA MIR (about 2500 lines); the HIR CFG reaches the same placement with a flag only where a join demands it.
- **Arena per compile:** hides the leaks and does not fix long-running programs.

## Stages

1. `compiler/flow` lands first (ownership thread).
   Drops for String behind the switch, replacing the #7687 scope stack; bootstrap unchanged with the switch off.
2. Switch on for the compiler's own build: ms2 equals ms3 and the leak count is zero for strings; measure memory against C.
3. Lists, maps, records, enums, BigInt: glue and descriptors; match bindings, closures, partial moves.
4. Switch on by default for LLVM; Debug follows when `emit_cl` lowers `MOP_DROP`.

## Future directions

Share the dataflow with `emit_cl`; remove flags where a join can be split instead.

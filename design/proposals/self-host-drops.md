# Drops in the self-hosted compiler

* Status: **Proposed** (2026-12-02, checked at `5e032514`)
* Authors: Claude
* Implementation: not yet implemented
* Supersedes / Extracted from: stage 2 of `self-hosting.md` (`leak_check` gate)

## Summary

- Problem: ms1 never frees anything, so a program built by ms1 uses 4x the memory of C `ms` (74 vs 18 MB to check one file) and spends the difference in page faults.
- Change: lowering marks where each owner ends, and the emitter calls real drop glue there; owners that may have moved carry a runtime flag.
- Decision requested: approve flags decided at run time instead of a move-state dataflow over MIR.

## Motivation

A loop that makes one string slice per iteration holds 2.7 MB under C `ms` and 30 MB per million iterations under ms1 (peak memory, not wall time; the page-fault share of the 74 vs 18 MB check is measured in `bench/perf` when slice 4 lands): every owned temporary, local and overwritten value leaks. `compiler/own` computes drop sites (`FnOwnFacts.exit_drops`), but nothing reads them, and they are too coarse to use: they list function-exit state only, so a local declared in a loop body is one site, not one per iteration. Descriptors that ms1 emits for records and enums are POD (kind 6), so even the runtime's own list and map drops stop at a record. The `self-hosting.md` gate for stage 2 includes `leak_check`; today ms1 fails it on every program.

## Proposed solution

Three layers, each landing as one PR and each gated by a three-stage bootstrap plus `tools/leak-check.ms`.

```ms
fn load(path String) String! {
	text := read(path)?       // owner: dropped at scope exit, unless moved
	return ok(text)           // move: the exit drop is skipped
}
```

## Detailed design

- **Glue (slice 1):** for every record, enum, nullable and result type that owns heap data (found by walking the types, as `shape.ms` already does), emit `@.drop.T` and `@.copy.T` and make its descriptor kind CUSTOM (10) with those hooks. A drop calls `ms_slot_drop` with the descriptor of each owned field at its LLVM offset (from `layout_of`); an enum switches on its tag; a copy does the same with `ms_slot_copy`. Lists, maps and strings already recurse through the runtime by element descriptor. Copies become deep, which `.clone()` of a list of records needs; today they alias.
- **Owners (slice 2):** lowering keeps a scope stack. Each local, parameter taken by `move`, and unbound temporary of an owned type is registered with its scope. A binding that only views (the checker's `views` set) is not an owner. Scope exit, `return`, `break`, `continue` and `?` emit the drops of the scopes they leave, innermost first.
- **Moves:** the ownership pass records, per function, the HIR nodes that consume a place (it computes `is_move` in `use_local` but does not store it), the locals that only view, and the results of calls that return a borrow (`ret_borrow`, and native signatures that return a borrow). A consuming read of a whole owner clears its flag. An owner whose reads are all borrows has no flag; LLVM removes the flags of straight-line owners whose address is not taken.
- **Partial moves:** `move s.name` leaves `s` partly owned. The flag is per owner, so the move drops `s`'s other owning fields at the move site and clears the owner's flag; a later write to the field is rejected by the checker already. Moves out of list elements are the same.
- **Borrowed results and parameters:** a parameter without `move`, a result recorded as a borrow, an interface view (`HK_IFACE_BOX`) and a `views` binding are not owners; nothing registers them.
- **Overwrite:** `x = value` on an owned local drops the old value first (the pass already lists these as `overwrite_drops`); field and element stores drop the old slot value.
- **Temporaries:** a call result, `.clone()` or constructor not bound to a name or consumed by a move is dropped after the statement.
- **Why flags and not a dataflow:** C `ms` runs a move-state dataflow over SSA-form MIR (about 2500 lines in `mir_elab*.c`). ms1's MIR keeps locals in memory, so the same pass would be a rewrite. A flag costs one byte store per move and is exact on every path, including `?` and loops. Drops are then placed where C places them (scope exits and overwrites), but moves are found at run time.
- **Leak gate:** `tools/leak-check.ms` runs the corpus with the stats runtime; each slice reports its count before and after in the PR.
- **Cranelift:** `emit_cl` consumes the same MIR ops; this proposal adds `MOP_DROP` and flag stores to MIR so the Cranelift thread can lower them. A build that uses `emit_cl` keeps the switch off, so its descriptors stay POD and nothing drops (Debug still leaks).

## Fit with the language

- **Memory model:** one owner per value; the drop runs once, at the owner's scope end, and `move` transfers it. No refcount, no hidden copy.
- **Platforms:** pure IR and runtime calls; no platform code.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `compiler/emit/src/emit_llvm.ms`, `shape.ms` | drop and copy glue, CUSTOM descriptors, `MOP_DROP` lowering | `emit_test.ms`, ms1-built programs under valgrind |
| `compiler/mir` | `MOP_DROP`, flag ops, scope registration in `lower.ms` | `mir_test.ms` |
| `compiler/own` | expose consuming nodes and view bindings | `own_test.ms` |
| `tools/leak-check.ms` run | ms1 builds a corpus program set | zero live blocks |

## Compatibility

No user-visible change. Programs built by ms1 free memory the way C `ms` programs do. A drop that runs twice or too early is a crash, so every slice runs the three-stage bootstrap (ms2 equals ms3) and the leak corpus.

## Alternatives considered

- **Do nothing:** ms1 stays at 4x memory and fails `leak_check`; the self-host cutover would regress every build's peak memory.
- **Port the C dataflow:** exact placement without flags, but it needs SSA MIR and about 2500 lines; the flag form is a fraction of that and can be tightened later with a dataflow that removes flags.
- **Arena per compile:** cheap, but a language program that runs long (a server) still leaks; it also hides the missing drops.
- **Use `FnOwnFacts` as is:** it has no per-scope or per-path drops.

## Stages

1. Ownership facts: consuming nodes, views, borrow results, with `own_test.ms` cases (own thread informed; additive).
2. Glue, scopes, owners, moves, flags, overwrites and temporaries behind the switch, off; bootstrap unchanged.
3. Match bindings, `?` and loop exits, closures, field and element stores; leak count per corpus program.
4. Switch on for LLVM when leak-check reports zero and ms2 equals ms3; Debug (`emit_cl`) keeps the switch off until the Cranelift thread lowers `MOP_DROP`.

## Future directions

A move-state dataflow that removes flags; arena-bulk drops for the compiler's own packed arrays.

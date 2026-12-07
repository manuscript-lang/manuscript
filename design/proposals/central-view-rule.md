# One rule for "this value is a view"

* Status: **Proposed** (2026-12-07, checked at `5b495be1c7`)
* Authors: [Claude](https://claude.ai/code/session_013KnEKDCoP3Z8rB4faH7bc5) for Chinmay
* Implementation: not yet implemented
* Direction: "decisions made site by site are exactly what the rules ban" (coordinator, 2026-12-07); fixes address the root cause, never a name or shape.

## Summary

- Problem: whether a local is a view (frees nothing, must be copied to be kept) is decided at many sites. Five missed sites became double frees (PR 8438).
- Change: one `Facts.storage` record per local and one copy helper; a MIR verifier rejects a free of a view.
- Decision requested: approve the staged plan below.

## Motivation

PR 8438 fixed five double frees, each found by running fixtures under `MS_ALLOC_LIBC=1`:

1. `take(items)` where `items` is a loop item of a temporary list.
2. `for chunk in chunks` where `chunks` is such an item.
3. Closure env drop after a faulting `__struct_close_*` already freed the list.
4. Set algebra moved a view of a key into the result.
5. `supplied(log, data.clone())`: a `hold` call returning a borrow of a fresh temporary.

Each is the same mistake: a value that only views another owner reached a place that frees or keeps it, and nothing forced a copy. Today the fact is spread over `Flow.copies`, `item_after`, `temp_items`, `whole_looks`, `owns_self`, `err_only_*`, `held_borrows`, `extra_looks` and `facts.alias`, and `own/drops.ms:owns` plus several `flow.ms` sites recombine them. Each fix added one more condition at one more site.

## Detailed design

Review (independent subagent, 2026-12-07) found the first draft wrong on where the fact is computed and what the verifier can see. This version follows it.

### 1. One record, computed where the decision is made (already `owner_locals`; see Stages)

- The choice of view or owner is made in `facts.ms:resolve_views` (liveness and path conflicts), not by flow events. So `Facts.storage[local]` is a `Facts` output, filled at the end of `resolve_views`.
- Values: `OWNS`, `VIEW`, `OWNS_CONTAINER` (`owns_self`: frees the container, views the elements), `OWNS_ERR` (`err_only_*`: frees only the `Err` payload). `VIEW` keeps its root set (`extra_looks` gives several).
- Not folded in: partial moves stay per place (`partly_moved`), and `whole_looks` stays a flag read when a field moves out. The record answers "does this local free what it holds", not "which parts remain".
- Evidence table, part of stage 1: every branch of `own/drops.ms:owns` (lines 41-75) mapped to a value, including the closure `fn_local` case.

### 2. One copy rule

- One helper, `Builder.copy_if_view(place, id)`, emits `FE_COPY` when a take reads a view of a temporary. It replaces the separate tests at `flow.ms` 736 (`operand`), 1274 (field and index reads) and 836-856 (loop items).
- `borrows_fresh_lender` already looks at the lending arguments (8438). It keeps that behaviour; extending it to every lending argument is a separate change and is not claimed here.
- `owns` reads `Facts.storage`, plus the existing parameter-mode rule.

### 3. Synthesized code

Compiler-made HIR (set algebra at `check_methods_map.ms` 262, 331, 581, 637; `__ao_` hoists in `check_expr.ms`) skips the user-level "is a view" error, so it must go through the same flow events. Stage 2 audits each site. Glue that frees after a call that may already have freed the block (case 3) gets one helper, `emit_close_then_drop`, which branches on `MOP_UNWINDING` after a synthesized close call.

### 4. Verifier

`verify_mir(module)` sees no flow facts. Stage 3 adds `MirFunc.view_locals` (set by lowering from `Facts.storage`; lowering must carry it through any local renumbering). The pass checks structurally: no `MOP_DROP`, `MOP_LIST_FREE_RAW` or `MOP_BOX_FREE` of a view local. This mostly re-checks `owns`, so its value is for the drops `lower.ms` synthesizes itself (lines 1646, 1662). The value-flow check "a view stored into an owner place was cloned" is not claimed; it needs def-use analysis and is an open question.

### 5. Run-time net

`MS_ALLOC_LIBC` is read only by the counting runtime, so the job uses the stats preset (`cmake --preset stats`). Measured today: 560 plain fixtures in 47 batches of 12, 4 parallel, about 4 minutes after the stats build. Runs on `main` Linux amd64 only; this is a check on a build mode, not a skipped test, but it needs the owner's nod under the platform-parity rule.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/flow/src/flow.ms` | `copy_if_view` helper | `flow_test.ms`: one case per row of Motivation |
| `tools/ms1/flow/src/facts.ms`, `tools/ms1/own/src/drops.ms` | `Facts.storage`; `owns` reads it | `own_test.ms` |
| `tools/ms1/mir/src/mir.ms`, `lower.ms`, `verify.ms` | `view_locals`, view-free check | `mir_test.ms`: hand-built bad MIR is rejected |
| `tools/ms1/mir/src/drop_glue.ms` | `emit_close_then_drop` | `faulting-close-in-list-releases-buffer.ms` |
| `.github/workflows/ci.yml` | libc-malloc job, `main` only | the job itself |

## Alternatives considered

- Do nothing: five double frees in one sweep show more are waiting.
- Clone at every loop item and borrowed read: removes the bug class, costs speed on hot paths, and contradicts "natural code is fast".
- Reference counts on lists and strings: one owner is the memory model; this reverses it.
- Only the libc-malloc net: finds bugs late and only where a fixture runs them.

## Stages

1. `is_temp_item_part` helper (PR 8442). Check: 8438 fixtures unchanged.
2. Verifier on the record that already exists. Finding while implementing: lowering already consumes one ownership record, `FnOwnFacts.owner_locals` (built by `owns`), so a new `Facts.storage` table adds no information over it. `MirFunc.owner_locals` carries it to `verify_mir`, which rejects a `MOP_DROP` of a local that is not an owner. A `var` parameter is exempt: assigning to one drops the old value. Check: 561 fixtures and the compiler's own build verify clean; a hand-built bad function is rejected (`block_param_test.ms`).
3. Only if a miss gets past stage 2: split `owner_locals` into the four states of section 1 and add the value-flow check.

## Open questions

- Do `owns_self` and `err_only_*` ever overlap on one local? Stage 2 must show it; if they do, they need a combined state.
- Is the value-flow check (a view stored into an owner place was cloned) worth a def-use pass? Recommend no until a miss gets past stages 1 to 3.

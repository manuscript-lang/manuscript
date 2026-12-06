# Fix `opt_fuse` Soundness Holes and Pattern Fragility

* Status: **Implemented** (2026-11-29; skeptical review: approved with revisions — all 7 soundness/design findings incorporated)
* Authors: Manuscript maintainers
* Implementation: `src/compiler/opt/opt_fuse.c`, `src/compiler/opt/opt_fuse_match.c`, `src/compiler/opt/opt_fuse_internal.h`, `src/compiler/opt/opt_fuse_unit.c`
* Issue: #7039

## Summary

- Problem: `opt_fuse` (`src/compiler/opt/opt_fuse.c`) has seven soundness bugs across `c->leave` exits, slot/list aliasing, `entry` setup hoisting, shared `counter + 1` increments, `entry` block parameters, and builder early returns, plus brittle shape limits (`FUSE_MAX_ACC 4`, literal instruction adjacency, `MT_BR` preheader only).
- Change: enforce unwind-only exit validation, disjoint slot/list tracking (peeling `ptr.field`), safe non-owning `entry` hoisting, `counter + 1` and `entry` param checks, and relax the brittle builder/preheader restrictions without changing MIR or language semantics.
- Decision requested: none (internal optimizer soundness and robustness fix; preserves existing chain fusion).

## Motivation

Verified in `src/compiler/opt/opt_fuse.c` (and against `tests/checks/ownership-counts/chain_fusion.mn` MIR):
- **Unchecked `c->leave` exits (`opt_fuse.c:137-202, 570`)**: `reader_body` populates `c->leave` and never inspects it. A reader `break` to `fu->exit` or early `return expr` passes `match`, and `leave_by_exit` (`570`) replaces `fu->acc[k]` in `c->leave` with `entry`'s non-dominating `MOP_Load`, miscompiling and failing `mv_use_ok` (`mir_verify.c:224`).
- **Unchecked slot/list aliasing (`opt_fuse.c:102-118`)**: `order_free` accepts any `MOP_Load`, `MOP_Put`, `MOP_Take`, `MOP_ListPush`, or `MOP_Drop` without checking target slots/lists, reordering conflicting `var` or list accesses.
- **Unchecked `entry` hoisting (`opt_fuse.c:90-98, 340-369`)**: `movable_setup` allows any `MOP_Put` (even on slots touched by `c->loop`) and any op with `(effects & ~MIR_E_ALLOC) == 0`, which includes `MM_MOVE`-consuming/owned-result ops (`MOP_TypeNew`, `MOP_AltNew`, `MOP_OptSome`, `MOP_ListLit`, `MOP_ClosureNew`, `MOP_IfaceNew`, `MOP_IfaceBorrow`).
- **Other soundness gaps**: `reader_uses` (`223-244`) does not check `c->uses[inc->res]`, so `mark_dead` (`520`) can delete a `counter + 1` reused in `c->body`; `match` (`412-416`) never checks `fu->entry->params.len == 0`; `builder_slot` (`320-324`) accepts `take S; drop` in non-unwind early-`return` blocks.
- **Shape fragility (`opt_fuse.c:34, 308-324, 437`)**: `FUSE_MAX_ACC` caps accumulators at 4; `builder_slot` requires consecutive `i, i+1, i+2` push indices; `match` rejects `fu->pre` ending in `MT_CONDBR`.

## Detailed design

No language, stdlib, or MIR representation change. `opt_fuse` keeps the owner-approved fault-order rule (`a-list-built-and-read-once-never-exists.md`).

### 1. Unwind-only exit validation and leak freedom

- Reject if `mir_bits_test(&c->leave, fu->exit)` (blocks `break` out of the reader loop).
- Define `is_unwind_block(b, allowed_targets)` requiring:
  - Terminator branches only within `allowed_targets`, or is `MT_FAULT`, `MT_UNREACHABLE`, or `MT_RET` returning `MIR_NONE` or `MOP_Undef` (blocks normal early `return expr`).
  - Instructions are only `MOP_Undef`, `MOP_Forget`, `MOP_Drop`, `MOP_DropIf`, `MOP_Take`, `MOP_Load`, `MOP_IConst`, `MOP_BConst`, or `MOP_CallRt` to `msrt_unwinding_pause`/`msrt_unwinding_resume` (`MIR_E_IO` unwind hooks).
- Require every `b` in `c->leave` to pass `is_unwind_block(b, &c->leave)` and contain no use of any `fu->acc[k]`, nor any use of `fu->list` outside `MOP_Drop(fu->list)` (allows shared unwind blocks reachable from both `c->body` and `fu->exit`, as in `chain_fusion.mn`, without undominated uses).
- **Leak-freedom on reader fault**: when `c->leave` is non-empty, refuse if `c->loop` mutates any non-scalar `MOP_Slot` other than `fu->slot`, has any `MM_MOVE` block parameter on `fu->header`, or defines an owned value (`mir_owned_values`) that can be live across `fu->site` (defined before `fu->take_at` or in another loop block and used at or after `fu->put_at`, or carried along a back-edge).
- Require builder fault-exit `take S; drop` blocks (`!in_loop`) to satisfy `is_unwind_block` over non-loop blocks (never an early `return`).

### 2. Disjoint slot and list tracking

- Peel `MOP_PtrField` chains back to their base pointer (since `opt_fieldload` precedes `opt_fuse` in `opt_pipeline.c:157-159`).
- Refuse if any `MOP_Load`, `MOP_Put`, or `MOP_Take` in `c->loop` (excluding `fu->slot`) or `c->body` has a base pointer not defined by `MOP_Slot`.
- Collect read (`MOP_Load`, `MOP_Take`) and written (`MOP_Put`, `MOP_Take`) `MOP_Slot` sets for `c->loop` (excluding `fu->slot`) and `c->body`; refuse if `writes(loop) ∩ (reads(body) ∪ writes(body)) != ∅` or `writes(body) ∩ (reads(loop) ∪ writes(loop)) != ∅`.
- Any `MOP_ListPush` outside `fu->slot`'s push must target a `MOP_Take` of a `MOP_Slot` disjoint from the other loop's read/written slots (and not read via `list.get`/`list.len` by the other loop). Any `MOP_Drop` in `c->loop` or `c->body` must drop a value owned within that same loop.

### 3. Safe `entry` hoisting, `entry` params, and `counter + 1`

- Require `f->blocks.ptr[fu->entry].params.len == 0` in `match`.
- In `setup_hoistable`, allow only:
  - `effects == 0` ops with zero `MM_MOVE` args and non-owned result (`!mir_result_mode(...)`),
  - `MOP_Slot` created in `fu->entry`,
  - `MOP_ListNew` whose single use is `MOP_Put` into a fresh `MOP_Slot` in `fu->entry` and whose capacity is `0` (`const_int_is(c, args[0], 0)`) or `c->loop` has no fault exits,
  - `MOP_Put(slot, val)` where `slot` is a `MOP_Slot` defined in `fu->entry`, or a scalar-typed `MOP_Slot` never read or written in `c->loop` or its fault exits (preserves `List.sum` fusion).
- In `reader_uses`, track each back-edge `step = MOP_IAdd(counter, 1)` and require `c->uses[step->res]` to equal the count of back-edge uses to `r` (so `mark_dead` never deletes a step reused in `c->body`).

### 4. Targeted robustness improvements

- In `builder_slot`: trace `take = take S` -> single-use `push = list.push take, elem` -> single-use `put S, push` in block `fu->site` (`take_at < push_at < put_at`) with no intervening effectful or `S`-touching instructions between `take_at` and `put_at`. In `apply`, move `[put_at + 1, site->insts.len)` to `cont`, and mark `{take_at, push_at, put_at}` and `[put_at + 1, ...)` dead (keeping intervening pure ops in `site`). Trace `take S` -> single-use `drop` on builder unwind exits by def-use in the same block.
- Raise `FUSE_MAX_ACC` from `4` to `16`.
- Allow `fu->pre` ending in `MT_CONDBR` or `MT_SWITCH` when `fu->header` appears in one target slot of `fu->pre`: in `apply`, split `fu->pre -> fu->header` into a new `pre` block forwarding `fu->pre`'s edge args to `fu->header` and placing hoisted setup/initial `put`s in the new block.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/opt_fuse.c` | Soundness fixes and relaxed builder/preheader matching | `opt_unit` + `chain_fusion.mn` + `.mn` regressions |
| `cmake/targets/compiler.cmake` | Register `opt_unit` unit test executable | `ctest --preset ci -R opt_unit` |
| `design/wiki/benchmarks-and-performance/a-list-built-and-read-once-never-exists.md` | Document `c->leave` unwind and disjoint-slot invariants | `make repo-check` |

## Alternatives considered

- **Do nothing**: leaves silent miscompilation bugs (`break`/`return` early exit, slot aliasing, `entry` hoisting, shared `counter + 1` deletion) in Release builds.
- **Delete `opt_fuse`**: removes all fusion bugs, but `closures_20M` regresses 2x (46 ms vs 23 ms) and `tests/checks/ownership-counts/chain_fusion.mn` fails its `allocs=8` gate.

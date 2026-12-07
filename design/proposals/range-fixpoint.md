# A range analysis that reaches a fixpoint

* Status: **Proposed** (2026-12-07, checked at `04dba556`; skeptical review: 11 findings, all applied below)
* Authors: Claude (for Chinmay)
* Implementation: not yet implemented
* Direction: "No patch fixes ... no guessed limits, retries, or size bumps" (project instructions)

## Summary

- Problem: `tools/ms1/opt/src/range.ms` assumes any counter stays below 2^62 (`COUNTER_BOUND`) and keeps one interval per local for the whole function.
- Change: one forward dataflow to a fixpoint, with widening at loop heads and a proven trip count for counters.
- Decision requested: approve replacing the pass, same output contract (`ADD_CHK`/`SUB_CHK`/`MUL_CHK` become unchecked only when proven).

## Motivation

- Guessed limit, unsound: a counter with initial value under 2^40 and step under 2^16 is assumed to stay below 2^62 (`range.ms`, `COUNTER_BOUND`). A `c += 65536` loop reaches 2^62 after about 2^46 iterations, roughly 19 hours at 1 ns each, which a long-running service can do; the check would then be wrongly gone. The fixed 6 rounds only lose precision (each round narrows from top), they do not remove checks wrongly.
- Guessed limit: `LEN_MAX = 2^47` assumes an address space. Five-level paging and 52-bit arm64 exceed it.
- Precision: facts are one interval per local for the whole function (flow-insensitive), so `j = i + 1` (i is itself a bounded counter, above 2^40 in the bound) is not "bounded" and keeps its checks.
- Measured: after #8346 the nested-loop `j += 1` is unchecked only because of the new branch facts; matmul and nbody still carry checks the C compiler removes.

## Detailed design

State and values:

- Interval `[lo, hi]` over `Int`, `bot` = empty (`lo > hi`). Tracked locals: `Int`-typed, not address-taken, not `var` parameters (as now). A state is one interval per tracked local. Keep the `ty == MIR_TY_INT` guards on transfer and rewrite; wrapping ops of that type are exact when the interval fits and top otherwise.
- Each block has an entry state; the entry block starts with every tracked local at top (an unassigned local on one path must not vanish at a join). Unreached blocks keep `bot` and are not rewritten.
- Instruction values keep one interval per instruction id, computed from the block's running state. After the fixpoint, one more pass in reverse post order recomputes every value from the final entry states; the rewrite reads those.

Transfer (per instruction, as now): `ICONST`, `LIST_LEN`/`STR_LEN`/`MAP_LEN` (`[0, INT64_MAX]`: no length constant; `i < n` already gives `i + 1` without overflow), `LOCAL_LOAD`, `LOCAL_STORE`, `ADD/SUB/MUL` and their `_CHK` forms (an overflowing interval op gives top), and `MOD_CHK` (`[0, b.hi - 1]` when both operands are non-negative). Successors come from `successors` in `unwind.ms`, with a `dst < nb` guard; `build_single_pred` is deleted.

Edges:

- A `BRIF` on `cmp` whose left operand is a load of tracked local `c` refines `c` on each edge (`refine_from_cmp`, already present). If the right operand is also a load of a tracked local, refine it with the swapped comparison. An edge whose refinement is empty is infeasible and carries nothing.
- A refinement applies only when the load, the compare and the branch are all in block `p`, and no store to that local lies after the load in `p`. A load in an earlier block gives no refinement.

Fixpoint:

- Worklist over blocks. A block's entry is the join of what arrives along forward edges (joined exactly) and what arrives along retreating edges (DFS back edges). The retreating part is widened against the entry the block already holds: a bound that the edge pushes past it goes to `INT64_MIN`/`INT64_MAX`. A value that only passes through an inner loop while an outer loop's bound grows is not widened (found while implementing: widening the whole entry lost `i <= MAX - 1` for an outer counter in a nested loop). Each bound moves to infinity at most once, so the pass ends.
- Joins and widening happen on states, so a fact from `j < n` flows into every block the branch dominates, including blocks that have several predecessors inside the branch's region.

Trip count (replaces the counter constants), applied once after the fixpoint, as a meet:

- Widening and the fixpoint run first with no trip count. Then, for each loop head `h`, the trip count may tighten a widened bound; after the meet one more pass checks the states are stable (they only shrink, so this ends).
- A loop head `h` has a counter `c` when: `h`'s branch stays in the loop on `c < b` or `c <= b` (a bottom-tested loop or a countdown has no counter and gets no bound); every store to `c` in the loop is `c = c + k` with `k.lo >= 1`, one per iteration path; `b` is not stored in the loop; and `c`'s interval from outside the loop and `b.hi` are finite.
- Then the back edge runs at most `T = (b.hi - c_entry.lo) / k.lo + 1` times (checked arithmetic; failure means no bound).
- A tracked local `x` is an accumulator of `h` when every store to `x` in the loop is `x = x + y`, lies directly in `h`'s own loop (not in a nested loop), and there is exactly one on each path through the body. Then `x.hi <= x_entry.hi + T * max(y.hi, 0)` and `x.lo >= x_entry.lo + T * min(y.lo, 0)`. `for i in 0..1000 { t += i }` gives `t <= 999 * 1000`, so the add is proven. `for i in 0..10 { for j in 0..1e9 { t += 1e9 } }` is not an accumulator of the outer loop.
- A loop bounded only by a parameter or a length has `b.hi` near `INT64_MAX`: `T` does not fit, so its accumulators stay checked. That is correct, and it is the cost of removing the guess.

Output: the same rewrite as now; `ms fmt` and the verifier are unaffected. A pass over a function visits each block a bounded number of times; compile time is measured before and after on the compiler's own build (`MS_BUILD_TIMES`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/opt/src/range.ms` | replace the rounds with the worklist, widening, trip count | `opt_test.ms`: bounded loop, unbounded param, nested loop with a faulting access (exists), accumulator, unproven accumulator, counter stored in the body |
| `tools/ms1/opt/src/inline.ms` | no change (calls `range_elide_func`) | existing inline range test |
| `design/wiki/compiler` | note the rule | `make repo-check` |

## Alternatives considered

- Do nothing: keeps an unconverged, guess-based pass. Rejected by the standing rule.
- Widening only, no trip count: sound and simple, but `t += i` in a counted loop keeps its check, a regression on `sum_1000` (existing test) and on every accumulator.
- Port C `opt_range*.c` (on SSA with block parameters): the MIR here is slot based; the shapes do not match, and the C pass also needs `opt_entry_range` call-site facts that do not exist here. A later stage can add call-site facts on top of this.

## Stages

1. Dataflow, edge refinement, widening; trip count off. Check: all current range tests except the accumulator one; Release `run` and `test` replays unchanged.
2. Trip count and accumulators. Check: `sum_1000` test; kernels' `matmul`, `nbody`, `particles` machine code shows no `jo` in the inner loops.

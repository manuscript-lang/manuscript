# Range analysis on SSA values

* Status: **Proposed** (2026-12-07, main at `23fc20d4`); skeptical review applied: soundness reads, narrowing, stage 3 rewritten, measurement gate
* Authors: [Claude](https://claude.ai/code)
* Builds on: [self-hosted-mir-ssa](self-hosted-mir-ssa.md), [range-fixpoint](range-fixpoint.md), [range-list-length](range-list-length.md)
* Implementation: `tools/ms1/opt/src/range_ssa.ms` (new), `tools/ms1/opt/src/opt.ms`

## Summary

- Problem: `range.ms` keeps one interval per `Int` local and per block, so its state is a vector of `blocks * locals` intervals, and every rule (`refine_load`, `writes_between`, the cross-block test, the 250000 state budget) exists to recover facts that a value already carries. After promotion a loop counter is a block parameter and a compare names its value.
- Change: the same analysis over values. An interval per value; a block parameter is the join of its edge arguments, widened at loop heads; a compare refines the values it names for the blocks the taken edge dominates. Same output contract: `ADD_CHK`/`SUB_CHK`/`MUL_CHK` become unchecked only when proven, and proven list reads lose their unwinding test.
- Staging: the new pass runs after promotion, as an additional pass, while the slot-based pass stays where it is. Once it elides at least what the old one does on the kernels and fixtures, the old one is retired and the budget constant goes with it.
- Gate: stage 1 is an experiment. After it runs, count the checked operations it removes from the kernels and fixtures beyond what the old pass removes. If it removes none and fits no compile-time budget, the pass is dropped and this document records that.
- Decision requested: approve stage 1 as that experiment; trip counts and list-length facts are separate stages.

## Motivation

- The state size limit (`RANGE_STATE_BUDGET`) makes the old pass drop facts on big functions. A per-value table has `values` entries, not `blocks * locals`.
- `range_trip.ms` and `range_list.ms` track counters and list lengths through slot loads and stores (28 slot references across `range*.ms`); on values each is a parameter with a start, a step and a compare.
- This is the first user of promotion in the optimizer, which is the reason for SSA.

## Detailed design

**Intervals.** `Interval`, `iv_add`, `iv_sub`, `iv_mul`, `iv_join`, `iv_meet`, `refine_from_cmp`, `swap_cmp` stay in `range_iv.ms`, unchanged. `vals[v]` is the interval of value `v`: `ICONST` exact, `LIST_LEN`/`STR_LEN`/`MAP_LEN` `[0, INT64_MAX]`, checked arithmetic by the interval rules, `MOD_CHK` as today, anything else of type `Int` top.

**Parameters.** `vals[p]` for parameter `p` of block `b` is the join over the edges into `b` of each argument read in the predecessor's context: `meet(vals[arg], refine[pred][arg])`, plus the refinement of the branch edge itself. An edge whose refinement is empty is infeasible: its target gets no contribution from it, and a block with no feasible edge is unreached (the old `edge_state` returning null). Blocks are visited in reverse post-order until no `vals` changes. An edge that retreats (`retreats` in `range_graph.ms`) widens: a bound that moved goes to infinity, as `widen_state` does. Forward edges join exactly. Each bound of a parameter widens at most once, which bounds the sweeps. Refinement maps depend on the other operand's interval, so they are recomputed on every sweep. Dominators come from `build_cfg` in `@mir/cfg.ms` (`idom`); the new pass does not use `range_graph.ms`'s `Cfg`. Every rule applies to `MIR_TY_INT` values only.

**Refinement.** A `BRIF` on `CMP_LT/LE/GT/GE a, b` gives, on each edge, a refined interval for `a` and for `b` (`refine_from_cmp`, as now). The refinement applies to uses of that value in blocks dominated by the edge's target when the target has one predecessor (the edge itself); otherwise the join point has no refinement. Each block carries a small map `value -> interval` inherited from its immediate dominator and extended by its own entry edge; a use reads `meet(vals[v], map[v])`. This replaces `refine_load` and its "no store between the load and the compare" rule, which a value does not need.

**Narrowing.** Widening leaves a loop counter at `[start, INF]` at its header; the refinement fixes uses inside the loop, but a use after the loop sees `c >= n.lo` with no upper bound. Stage 1 therefore keeps the checks on values used after a loop; stage 2 recovers them.

**Trip counts (stage 2).** A loop header parameter `c` with start `s`, one latch argument `c + k` (`k` constant, positive) and an exit test `c < n` has `c <= hi(n) - 1` inside the loop and `c <= hi(n)` after; a parameter updated by `c' = c + d` in the body gets the cap `hi(c) + trips * hi(d)`. This is `range_trip.ms` on values: the count is derived from the intervals of `s` and `n`, as now, with no guessed number.

**List-length facts (stage 3, deferred).** Lists stay slots after promotion, so `range_list.ms` keeps matching slot loads, stores and drops; proving a read in range needs "no write to the list on any path between the length and the read", a memory question that values do not answer. Stage 3 is a different mechanism and gets its own proposal once stages 1 and 2 are measured.

**Stage 1 scope.** Parameters, refinement, and the rewrite of checked arithmetic. It runs after the final `forward_fold` and dead-code loop in `optimize_mir_in_place`, so constants are folded, and the old pass is not skipped. Everything else stays with the old pass. Promoting before `range_elide_func` and `inline` is the real alternative; it is not done because `inline` and the passes before it work on slot form (see the fusion note in `opt.ms`).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `tools/ms1/opt/src/range_ssa.ms` (new) | the analysis and rewrite | `range_ssa_test.ms`: counted loop; nested loops; a value that overflows (stays checked); a join of two refined arms; a guard whose target has two predecessors (no refinement); a use after the guard; an infeasible branch; `t_blk == e_blk`; a countdown loop; two latches; a `c += 65536` loop that keeps its check; a bound near `INT64_MAX`; a non-`Int` value |
| `tools/ms1/opt/src/opt.ms` | run it after `promote_module_locals` | `opt_test.ms`; conform `run` phases both backends |
| `tools/ms1/opt/src/range*.ms` | retired in stage 4 | |

## Alternatives considered

- Port the slot-based pass as is: it needs the loads and stores promotion removed.
- One interval per block per value (sparse conditional propagation over dominators): more precise for values refined differently in different blocks, but the refinement map above gives the same result for compare-guarded blocks at a fraction of the state.
- Do nothing: the pass keeps working on slots only while the optimizer runs before promotion, so every later pass inherits the ordering constraint.

## Testing

- Unit: the cases in the table, each checking that `ADD_CHK` becomes `ADD` only where the interval proves it.
- Kernels: checked ops left in `matmul_200`, `nbody_200k`, `sieve_5M`, `stencil_1000_20` with and without the pass (today: 130 `chk` operations remain in the whole kernel program after the old pass), a machine-code check that removed checks leave no `jo`, and compile time against a budget of 3% of a Release build; no kernel slower.
- Conform: `run`, `run-debug` and `test` phases against `tests/selfhost-baseline.txt`.

## Risks

- A refinement used outside the blocks it dominates would be unsound; the dominator-inherited map prevents that, and the verifier's dominance check already guarantees the values exist there.
- Widening on a retreating edge that is not a natural loop; `retreats` already handles it for the old pass.

## Result: dropped (measured)

The stage 1 pass was built and unit tested (counted loop counter elided, unbounded counter kept,
guard narrows only its branch, `INT64_MAX + 1` kept). On the kernel suite
(`ms build bench/perf/kernels/ms/ms.toml --emit mir --opt`) it left 130 `add.chk`, `sub.chk` and
`mul.chk` ops, the same as the slot-based pass alone, and the MIR was identical (7546 lines).
The gate was "remove checks the old pass leaves"; it removed none, so the pass is not merged.
The remaining checks depend on data (sums, products, loaded values), which stage 1 cannot bound.
Stage 2 (trip counts) is the only part that could change this and needs its own measured case.

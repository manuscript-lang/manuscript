# Run the self-hosted optimizer passes on SSA values, not slots

* Status: **Port 1 (list fusion) implemented, the rest proposed** (2026-12-07)
* Authors: [Claude](https://claude.ai/code)
* Direction: finish [self-hosted-mir-ssa](self-hosted-mir-ssa.md): promotion runs first, and a local stays a slot only where an address is needed (Chinmay via the coordinator, 2026-12-07).

## Summary

- Problem: promotion runs last in `optimize_mir_in_place`. Every pass before it (fuse, strjoin, strgrow, splitview, closure, range, inline's copy) matches loads and stores of counters and lengths, so those passes cannot see SSA and the order is a constraint, not a design. A pass that runs after promotion silently stops matching (closures_20M went 2.7x slower when promotion ran first).
- Change: port the passes to match block parameters and edge arguments, one pass per PR, until promotion can run first. Slots stay for lists, strings and other values whose address is taken (`list.append(&L, e)`).
- Measured target: no kernel slower in Release or Debug; the optimized-MIR instruction count of each kernel unchanged or lower; compile time within 3%.

## Motivation

The state after the SSA stages 1 to 3 (merged): both backends and every pass after promotion see SSA, but only because promotion is last. `fuse.ms` is the clearest case. Its matcher (689 lines) finds the builder and reader loops through slot facts: "local c has two stores, one in X and one in the latch; its loads feed only `cmp.lt`, the step and `list.get`". In SSA those facts are structural: the counter is a parameter of the reader header, its entry argument is the constant 0, its latch argument is `c + 1`, and its uses are the compare, the add and `list.get`. The slot form needs `gather`, `touched`, `only_store`, `block_of` scans and an `addr_taken` table to recover what block parameters state directly.

## Detailed design

Order of ports, each one PR with its own measurement, each keeping the old order working until the last PR flips it:

1. **fuse** (list fusion): implemented. `fuse_lists` moved out of `inline_module` (which keeps the range facts, now `range_pipelines`) to the end of `optimize_mir_in_place`, after promotion, forward folding and dead-code removal. The matcher reads block parameters: the reader header has the counter as a parameter (entry argument 0, latch argument `c + 1`, `c + 1` used by the latch only), `cmp.lt c, list.len(loaded)`, and a counter read only by element reads of the reader's own list. The list `L` stays a slot (its address is taken). The rewrite moves the setup above the builder loop, stores the element in a fresh local at the append, runs the reader body there, and sends the builder's exit to the reader's exit. The reader's other carried values (which must be scalars) are put in locals while the loops are joined and `promote_locals` runs again, so the fused loop has them as parameters of the builder's header. Everything the reader reads must be defined outside the builder's loop. Faults: when both loops can fault, the first reported may be the reader's, as before.
2. **strgrow and splitview.** They match string locals, which stay slots, and track no counter. A port only changes how they find the loop and the length; it is justified only if it shrinks the matcher. Decide after port 1 from the diff size. `strjoin` already works on values; nothing to port.
3. **closure and inline.** Not a port but a rewrite. `closure.ms` finds bound closures by per-local store counts and `collect_addr_taken`, and builds environments with `local.addr` and `local.store`. `inline.ms` allocates fresh slots (`local_map`, `ret_loc`), stores arguments into callee parameter slots and aliases `var` parameters. With several `ret`s the return slot becomes a parameter of the continuation block. Inline must either emit SSA or be followed by a promotion of the inlined function; this is the cost of the flip and is decided with measured compile time (promotion on pre-inline bodies, then again on inlined ones).
4. **range**: the slot dataflow stays; the value version removed no checks (see [range-on-values](self-hosted-range-on-values.md)).
5. **flip**, only if ports 1 to 3 land and the compile-time cost is within budget: `promote_module_locals` moves to the start of `optimize_mir_in_place`.

During the transition a pass accepts only the form its position in the pipeline gives it, so no matcher is duplicated: fuse is ported with a promotion call placed before it inside `inline_module`, and the old order is kept for the other passes until their port.

Each port keeps one matcher. Backends are untouched (they see MIR only).

## Fit with the language

- **Memory model:** no change; a list or string with its address taken stays a slot, as the design says.
- **Platforms:** MIR only.

## Alternatives considered

- Do nothing (the reviewer's recommended default; the gate for each port is that it shrinks the matcher or enables a pass): the order works and all kernels are at their best. The cost is the standing constraint "any new pass must run before promotion and match slots", and the matcher size above. This is the main case against the work; the argument for it is that new passes (range trip counts, loop-invariant code motion, a second fusion shape) are written once on values instead of twice.
- Run both forms: keep the slot passes and add value passes next to them. Rejected: duplicates every matcher.
- Port only fuse and leave the rest: leaves promotion last and the constraint in place.
- Un-promote before slot passes: a de-SSA pass costs compile time and loses the facts a value pass needs.

## Testing

- Per port: the pass's existing tests recompiled to run after promotion (closures chain, a reader that exits early, owned elements, a list read twice, a stage that prints).
- A "pass fired" assertion per port on the kernels (fused-loop count, grown-string count): checksums and instruction counts do not show a pass that silently stopped matching.
- Inline then promote: a test with several `ret`s, a `var` parameter and recursion.
- Baselines recorded first: `closures_20M` callgrind count and the optimized-MIR line count on `main`, compile time with the cache off, Release and Debug (Debug has its own backend peepholes). The earlier SSA work cost about 8% compile time; the 3% budget applies to each port on top of that.
- Kernel gate per PR: optimized-MIR line count and checked-op count against `main`, kernel checksums in Release and Debug, and `closures_20M` instruction count (callgrind) equal to the slot pass's (about 10.2M).
- Compile time with the cache off, before and after, within 3%.
- `tools/selfhost-check.ms` against `tests/selfhost-baseline.txt`; `ms1 test` fixtures identical to before.

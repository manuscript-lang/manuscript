# Fuse a temporary list into the loop that reads it, in the self-hosted compiler

* Status: **Implemented** (2026-12-03)
* Authors: [Claude](https://claude.ai/code)
* Implementation: `tools/ms1/opt/src/fuse.ms`, one step of `optimize_mir`
* Direction: "pretty much all the output needs to be as fast as previous" (Chinmay, 2026-12-03). The C design is [fuse-list-loops](fuse-list-loops.md).

## Summary

- Problem: `xs.map(f).filter(g).sum()` builds a list per stage and reads each back once. After known-closure inlining, the `closures` kernel is 19.1M instructions in ms1 against 10.3M in C; the whole difference is the lists.
- Change: a pass finds a builder loop that appends to a local list and the loop that reads that list once, and runs the reader's body at the append. The list never exists.
- Measured target: the `closures` kernel to C's count or better; no other kernel changes.

## Motivation

After #7881 the kernel's stage loops are inlined into one function. Its MIR (callgrind: 15.4M of the 19.1M instructions are here) holds, per stage, a builder loop and a reader loop:

```
bb17: i = load l25; n = load l23; brif i < n, bb18, bb20
bb18: e = list.get(load l22, i); r = add.chk e, k
      a = local.addr l24; list.append a, r; l25 = i + 1; jmp bb17
bb20: l26 = load l24            // the finished list
      l27 = list.len(l26); l28 = list.new; l29 = 0; jmp bb21
bb21: brif load l29 < load l27, bb22, bb24
bb22: x = list.get(load l26, load l29) ...   // reader body
bb23: l29 = l29 + 1; jmp bb21
```

Each stage allocates, writes, reads and frees (no free yet: the leak is the drop thread's) a heap list. LLVM cannot remove it: the list is behind `ms_list_extend_grow` and a heap pointer.

## Detailed design

Locals are memory in ms1's MIR, so a reader's carried values (`l13`, `l14`) need no block parameters: they are locals already.

**Match** (all on one function, before inlining's final cleanup):

1. A builder local `L`: its address is taken only by `list.append` in one block `S` of one loop `B`, and one `list.new` stores it before `B`. Its value is loaded once, in the loop's exit block `X`, and that is the only other use (plus drops of it, which the pass deletes with the list).
2. A reader local `R` that `X` fills from `L` and nothing else writes; its uses are one `list.len` (in `X`), `list.get(R, c)` where `c` is a counter local, and drops.
3. The counter `c`: set to 0 in `X`, compared `c < len` in the reader's header `H`, incremented by 1 once, in a latch block that jumps to `H`, and read nowhere else except as the `list.get` index.
4. The reader's body is the blocks that reach `H`'s latch; the blocks reachable from `H` that are not in it are its exit, and there must be exactly one entry into that exit, from `H` (an early exit, as in `any` or `find`, is rejected: it would skip builder iterations that were to run). Both loops, and `X`'s setup, hold only local loads and stores, pure operations, checked arithmetic, list reads and the one append: no call, indirect call, drop, store through a pointer or any operation the unwinding pass counts as parking. This keeps the effects the same when the iterations interleave; only which fault comes first may change. The locals one loop writes are disjoint from those the other reads or writes, except `L`/`R`, the counter and the element local the pass introduces; the append's address is matched through its `local.addr`, and `R`'s copy and the length are matched through the loads that fill them. `X`'s setup is constant stores, pure operations, `list.new` and local stores.
5. Elements are scalars (`Int`, `Float`, `Bool`): no ownership moves through the append.

**Rewrite**: move `X`'s setup, minus `R`, the length and the counter, to the end of `B`'s pre-header. Replace the `list.append(&L, e)` in `S` by `store E, e` into a fresh local and a jump into the reader's body entry, with each `list.get(R, c)` there reading `E`. The latch jumps to the rest of `S` (the instructions after the append) instead of `H`. `X` jumps to `Y`. The pass fuses one pair per call and `optimize_mir` calls it in a loop with forward folding and dead-code removal until nothing fuses (the kernel's reader body is the next stage's builder, so a chain fuses from the first pair on); the cleanup passes drop the dead counter, length and list stores. The hoisted setup stays inside the enclosing loop the builder is in, so a `list.new` there still runs once per outer iteration.

**Faults**: when both loops can fault, the fault reported first may come from the reader, as in the C pass and approved there (2026-11-23). **Unwinding**: a test in the reader body stays; one in `X` that guarded the builder's own parks stays in `X`. **Drops**: when the owned-values pass lands in lowering, a drop of `L` or `R` in `X` or `Y` is deleted with the list; elements are scalars, so nothing else needs dropping.

## Fit with the language

- **Memory model:** the pass removes a heap block nobody else can name: `L` and `R` are local, unaliased, and read once.
- **Platforms:** MIR only; both backends see ordinary blocks. Debug skips the optimizer.

## Alternatives considered

- Port `opt_fuse*.c` (1,490 lines): it matches block parameters and slots; ms1 has memory locals, so the matcher would be rewritten anyway.
- Fuse in lowering by pattern on `.map(...).filter(...)`: only literal lambdas with no calls; breaks on a named function or a helper that builds a list.
- Let LLVM remove the allocation: the grow call and the heap pointer block it, and `noinline` on every function keeps the structure.
- Do nothing: every list pipeline pays an allocation and a write and read per stage. The C pass recovered the same share in its kernel (37 ms staged to 9 ms fused by hand); the ms1 estimate is from that kernel, and the real number is measured in the PR.
- Reuse one allocation across stages: removes the allocation only, not the write and read per element.

## Testing

- `tests/lang/lists/chain-fuses-into-one-loop.ms`: results of `map`/`filter`/`sum` chains (captures, empty source, a source built by a loop, a stage that prints keeps its staged order, a list read twice) against the C `ms` recording.
- `closures_20M` (callgrind): 19.1M to 10.17M instructions, C 10.32M; the conformance run phase has the same failures with and without the pass.
- Cases the match declines, by its conditions: a stage whose closures print (the fixture), a list read twice, a reader that leaves early, owned elements.

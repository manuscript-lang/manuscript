# Reserve before a counted push loop

* Status: **Proposed** (2026-12-07, checked at `da5839d4`); skeptical review: approve with changes (pass slot, cost experiment, reserve limits), applied below
* Authors: [Claude](https://claude.ai/code)
* Implementation: `src/compiler/opt/opt_pushreserve.c`; the pass emits the reserve itself when the loop has none (the loop must append once on every iteration), and reuses one the program wrote
* Issue: #8542
* Direction: "lets do the optimizer pass" (Chinmay, 2026-12-07)

## Summary

- Problem: `out.append(x)` in a counted loop checks the builder's capacity on every byte, which blocks vectorizing and keeps Manuscript byte loops about 1.5x slower than the C runtime.
- Change: a pass reserves the loop's trip count once before the loop and turns each checked push inside it into a push with no capacity test.
- Decision requested: approve the pass and its conservative loop shape.

## Motivation

`Bytes.reversed` written in Manuscript, 2M reversals of 72 bytes, median of 3 (`/tmp/rv.ms` shape from #8542):

```
n := self.length()
var out = BytesBuilder()
out.reserve(n)
for at in 0..n { out.append(self[n - 1 - at]) }
return out.build()
```

- Release 0.18 s, ReleaseFast 0.15 s, C `msrt_bytes_reversed` 0.09 s.
- The index check is already proved away (`list.get.u`). What remains per byte is `bytes.push`, which tests `len < cap` and falls back to `msrt_bytes_append`.
- Measured: with the capacity test removed from the emitted `bytes.push` (a throwaway edit of `emit_string.c`) the same loop runs in 0.066 s in Release and ReleaseFast, faster than C. Allocation and `build` cost 0.04 s of the 0.18 s, so the check is the rest.
- Writing `reserve` by hand does not help: the compiler cannot connect it to the loop.
- Runtime code cannot move from C to Manuscript without a speed loss until this is fixed (the standing "as fast as C" rule).

## Detailed design

A new pass `opt_pushreserve` in `src/compiler/opt/`, run after `range` and before `bytesfast` (`opt_pipeline.c`). At that point the loop holds a call to the extern with role `MR_BYTES_APPEND`; `MOP_BytesPush` only appears when `bytesfast` inlines it (`opt_bytesfast.c:159`). So the pass retargets the call to a second role, `MR_BYTES_APPEND_RESERVED`, and `bytesfast` builds a second shared helper for it with no capacity test and no slow-path call.

**Loop shape (all must hold, else nothing changes):**

- The loop has one header, one exit edge (from the header test), and no nested loop.
- A counter block parameter `c` starts at `a` and steps `c + 1` on the back edge; the header tests `c < N` (`range` already finds these as bounded counters, `opt_range.c`).
- The loop body has exactly one call with role `MR_BYTES_APPEND`, executed at most once per iteration on every path.
- Its builder address `P` is a slot whose only uses inside the loop are that call. Any other call, store or escape of `P` in the loop disqualifies it.
- `N - a` is computed before the loop from values that dominate the header.

**Rewrite:**

- In the preheader, emit `msrt_bytesbuilder_reserve(P, N - a)` (a non-positive count does nothing, as that function already says).
- Retarget the call to `MR_BYTES_APPEND_RESERVED`. Its helper keeps the byte-value test and drops the capacity test and the slow-path call.
- Capacity is enough because there is at most one push per iteration and exactly `N - a` iterations, with no early exit.

**Backends:**

- The reserved helper is MIR built in `opt_bytesfast.c`: it lowers through both backends with no emitter change. Both backends run the same conformance fixture.
- If a push op without the capacity test is simpler than a second helper, it goes in `emit_string.c` and `cl_string.c` together.

**Semantics preserved:**

- A fault in the body leaves a builder with more capacity than before, which no program can see.
- No early exit means the reserve asks for exactly the bytes a complete run appends, so a loop that finishes needs no memory it would not have needed. A body that faults on an early iteration (a non-byte value, an index fault) now holds the full reservation first. Only a count beyond available memory could change which fault shows (out of memory instead of the body's fault); nothing caps the count, because a cap would be a guess.
- `msrt_bytesbuilder_reserve` already ignores a non-positive count and applies the runtime's size limit, as `append` does.
- Unwinding is unchanged: `reserve` is a runtime call that can fault, and the preheader is outside the loop's closing scopes.

**Not covered (left as today):** `while` loops with unproved counts, loops with `break` or `return`, two pushes per iteration, a push in a called function (inlining runs first and may expose it).

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/opt/opt_pushreserve.c` | new pass | MIR snapshot: preheader reserve, `bytes.push.u` |
| `src/compiler/opt/opt_pipeline.c` | register after `range` | pipeline order test |
| `src/compiler/opt/opt_bytesfast.c`, `lower_native_roles.c` | `MR_BYTES_APPEND_RESERVED` role and helper | `bytes-counted-push` fixture on both backends |
| `tests/` | negative cases: break, two pushes, escaped slot, nested loop, a body that faults early | checks stay, the fault is the body's |
| `bench/perf/` | `reversed` and a fill loop vs C | dated result page |

## Alternatives considered

- Do nothing: Manuscript byte loops stay about 1.5x slower than C, so runtime code stays in C. Measured above.
- A builder-free constructor (`Bytes(length: n) { at => ... }`): fast, but a new user-visible API, and every existing append loop stays slow.
- ReleaseFast only: tested at `da5839d4`, it removes index checks (0.18 s to 0.15 s) but not the capacity check.
- Let `bytesfast` trust a hand-written `reserve(n)` before the loop (the reviewer's smaller option): same unchecked helper, but it needs the same loop and trip-count proof and leaves natural code without `reserve` slow. The pass does the reserve itself, so it is the superset.
- Swap in place with `get` and `set`: measured 1.0 s, because `BytesBuilder.get` makes a view per call.

# UInt lengths, counts and indexes

## Summary

- Problem: negative list indexes are gone (#8549), yet `length()`, `get`, `index_of`, capacities and every offset are `Int`, so the type allows values the API faults on.
- Change: add `UInt` (the same type as `UInt64`), make lengths, counts, capacities and positions `UInt`, and teach ranges and literals to follow the other operand.
- Decision requested: approved by Chinmay on 2026-12-08, then widened to one PR that carries every stage.

## Status

Approved by Chinmay, 2026-12-08: a `UInt` alias, generic ranges, UInt indexing, literals adopting the other side, `var i = 0` staying `Int` with no back-inference, UInt underflow faulting. All stages ship in one PR (Chinmay, 2026-12-09: "do it as one big PR"). `String.slice` takes `UInt` bounds, so negative-from-end bounds are gone. Skeptical review: see Review.

## Problem

Measured (hypothesis for stage 2, reproduce by changing `fn List[T].length() Int` to `UInt` in `collections.ms` and running `ms check --only types src/stdlib --std`) on `623dae47`: with only `List.length()` switched to `UInt`, `ms check --only types src/stdlib --std` gives 1,336 distinct errors:

| Count | Shape | Example |
| --- | --- | --- |
| 860 | an `Int` variable used as an index or argument | `xs[pos]` with `var pos = 0` |
| 266 | mixed compare or arithmetic | `pos < xs.length()` |
| 150 | argument mismatch | `f(xs.length())` where `f(n Int)` |
| 22 | `List(reserve:)` and `or` fallbacks | `xs.index_of(x) or 0` |

About 11,000 `.length()` calls exist (tests/lang 3,120, stdlib 1,275, bench 719, ms1 5,418). Three idioms break by design: `xs.length() - 1` on an empty list, `(i - context).max(0)` (signed saturation), and `while i >= 0` countdown loops.

## Detailed design

**Type.** `UInt` is a primitive name resolved to `UInt64`, as `Int64` resolves to `Int` (`resolver_primitive`).

**Ranges.** `start..end` is `range[T RangeInteger & Clonable](start, end T) List[T]` over every integer type. `for i in a..b` counts directly for `Int` and `UInt` (`counter_range` in `lower_for.c`: unsigned compare for `UInt`); other widths walk the list.

**Literals.** A number literal passed for a bare type variable is typed after the other arguments and adopts their type (`calls.c`, `adopts_late`). A literal beside a type variable bounded by numeric types adopts it (`literal_hint`), so `n += 1` works on `T Numeric`.

```
var n UInt = 3
for i in 0..n { }        // i is UInt
for i in -1..n { }       // error: literal -1 is out of range for UInt64
start := 1
for i in start..n { }    // error: expected Int, found UInt64 (in argument 'end' of ..)
```

**Later stages.** Subscripts and `get/set/insert/remove/splice/take/drop/truncate/reserve` take `UInt`; `length()`, `count`, `capacity`, `index_of` and `find_index` return it. MIR keeps `Int` words; the checker records a conversion on a `UInt` subscript (`MS_CONV_UINT_INDEX`) that lowering emits as `conv`, and `length()` lowers as `conv` of `list.len`. Idioms: write `if x > 0 { x - 1 }` and `var i = n; while i > 0 { i -= 1 }`. Signed arithmetic on a position (`rotate(by Int)`) converts once with `to_uint64()`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `check/builtins.def`, `resolve.c`, `abi/prelude.h`, `tooling/guide.c` | `UInt` name | `uint-ranges-and-literals` |
| `check/calls.c`, `call_report.c`, `exprs_ops.c` | late literals, generic bounds, diagnostics | `range-bound-signedness`, `range-operator-type` |
| `check/implements.c` | type-set variables call shared operations | `type-set-shared-operations` |
| `lower/lower_for.c` | typed counter loops | `uint-ranges-and-literals` |
| `stdlib/collections/collections.ms` | generic `range` | same |

## Alternatives considered

- Do nothing: keeps lengths that can never be negative typed as if they could.
- A distinct `UInt` type with implicit `Int` conversion: hides the underflow the type exists to expose.
- Back-inferring `var i = 0` from later use: needs whole-function inference the checker lacks; rejected by Chinmay.
- Subscripts accepting `Int` and `UInt`: keeps the old half-typed state.

## Stages (all in this PR)

1. Compiler groundwork: alias, literals, ranges, typed loops.
2. Subscripts: `xs[i]`, `xs[i] = v` and `bytes[i]` take a `UInt` (`MS_CONV_UINT_INDEX` reads the word as an `Int`). Natives, method arguments and `c_*` helpers convert explicitly in lowering (`checked_index`, `c_as_int`).
3. Native and extern signatures declared with `UInt`: List, Bytes, String, CMemory. Runtime externs in `.ms` must match the types the optimizer creates (`opt_strfuse.c`); the MIR verifier names the callee and argument on a mismatch.
4. Stdlib modules, then `tests/lang`, `tests/diagnostics`, fuzz generators, documentation.
5. `tools/ms1`: only if repo-check's lint gate type-checks it against the new stdlib (it does); decided with Chinmay.

## Hazards found while migrating

- A sentinel `-1` becomes `NO_POS` (the maximum `UInt`) or a `UInt?`. `NO_POS > 0`, `+ 1` and `< length()` all change meaning; test equality only.
- `x.length() - 1` on an empty collection now faults ("Int overflow"). Guard with `is_empty()` or write `while i > 0 { i -= 1 }`.
- A "no limit" argument that is the maximum `UInt` must not collide with a `NO_POS` check.
- Dropped `>= 0` guards: `if l >= 0 and self.kind[l] == ...` became unguarded when the sentinel moved; keep `l != NONE`.
- Std files are not type-checked by `ms check` (unused std functions only fail at lowering); `/tmp`-style per-file checks found the rest. A permanent std self-check is follow-up work.

## Measured

- Instruction counts (`make perf-counts`, same machine, `623dae47` against this change): 22 programs within 0.33% (guard-image +0.33%, guard-http-request-small +0.25%, the rest under 0.1%). Counter loops over `Int` lower to the same MIR.
- A generic `range` must size its list without converting `end - start` to `Int` (it can overflow Int8 to Int32 spans). A variable bounded by a type set now calls the operations the interfaces shared by all its members declare (`add_variable_operations` in `implements.c`), so `range` estimates with `to_float`. `callgrind` on `(0..2_000_000).map(...)` x20: 761,343,672 instructions for the generic range and for a hand-written `Int` loop with `reserve`; the loss is gone.

- Stage 3 (this PR, `make perf-counts` on the same idle machine, base `origin/main` in a worktree): 20 of 22 programs within 0.3%. `lz` -11.0%, `guard-image` -2.3%, `guard-http-request` -3.5%, `guard-http-request-small` +2.2% (the two http guards swing +-4% between runs of the same binary), `guard-csvcells` +0.9%. `graph` -28% is not comparable: its source changed to `UInt` lengths.
- Why the optimizer changed: `UInt` loops lost things the `Int` ones had, and each cost 4% to 20% before the fix. (1) The range analysis treated unsigned compares, `conv`, `uadd/usub/udiv/urem.chk` as unknown, so bounds checks stayed. (2) An unsigned counter was not recognised as a counter, and `x < n` narrowing was dropped because a narrowed bound `[MIN, n-1]` was read as "unknown" for a `UInt`. (3) The `string.view`, `bytes.read_word` and `bytes.index_of_byte` fast paths and the f-string join matched `Int` parameters only. (4) After `t < 256` is false, `t - 256` cannot underflow, and `a - b` never exceeds `a`; the pass now records unsigned order facts (`RgRel.uns`, read only by the `usub.chk` proof) and bounds an unsigned difference by its minuend, so `start + k` in a copy loop loses its check. Fixture: `tests/commands/build/emit-unsigned-sub-after-compare`.
- Soundness price: a `UInt` can pass 2^63, so an unsigned value that grows without a counter's small steps widens to "any word", not `INT64_MAX`.
- `lz` first ran 7.5% more instructions: the decompress copy loop `for k in 0..len` over a `UInt` `len` the compiler cannot bound cost 17 instructions per iteration against 13, because LLVM sees a bound that may be a full 64-bit word and adds induction variables. Masking `len` below 2^63 removed the cost, so the cause was the missing "non-negative" fact, not the arithmetic. Fix: the range lowering clamps an unsigned bound of 2^63 or more to `INT64_MAX` when the start is below 2^63. A counter would need 2^63 steps to tell the difference (the range pass already bounds counters at `INT64_MAX / 2`), and a start at or above 2^63 keeps its bound. Tests: `tests/lang/numbers/uint-range-bounds.ms`.
- What remains: `guard-csvcells` pays +0.9% for the reader cache storing `position + 1` (0 means empty) instead of `-1`.

## Review

- Do nothing: stage 1 alone changes no length type; it exists so stage 2 can land without a checker change. Its value is that `UInt` counters and ranges already work (`for i in 0..n`).
- An independent reviewer read the full diff on the previous base and found: an unsound widening of a `UInt` to `INT64_MAX` (fixed: only counters stay bounded), narrowing lost for `UInt` (fixed in `rg_get`), and missing `UInt` cases in the string fast paths (fixed). The range-pass edits since (unsigned order facts, minuend bound) were checked by the new MIR fixture, `ctest`, and the full conform run.
- The reviewer checked `UINT64_MAX` bounds, empty and reversed ranges, `Int` ranges with literal bounds, file sizes and nested `match`: no defects. It asked for a measurement of the `reserve` loss and a fix to a displaced doc comment (fixed).

## Open questions

- Signed saturation (`(i - context).max(0)`) has no UInt spelling; recommendation: write `if i > context { i - context } else { 0 }` first and add a method only if it recurs in stage 3.
- Which types stage 2 converts beyond `List`, `Bytes`, `String`, `CMemory`; recommendation: the same family plus `Set`, `Map`, `Deque`, `Queue`, `BitSet`, `Histogram.count`.

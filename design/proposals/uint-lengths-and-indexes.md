# UInt lengths, counts and indexes

## Summary

- Problem: negative list indexes are gone (#8549), yet `length()`, `get`, `index_of`, capacities and every offset are `Int`, so the type allows values the API faults on.
- Change: add `UInt` (the same type as `UInt64`), make lengths, counts, capacities and positions `UInt`, and teach ranges and literals to follow the other operand.
- Decision requested: approved by Chinmay on 2026-12-08 for stage 1; later stages wait on the extern-declaration work.

## Status

Approved by Chinmay, 2026-12-08: a `UInt` alias, generic ranges, UInt indexing, literals adopting the other side, `var i = 0` staying `Int` with no back-inference, UInt underflow faulting. Stage 1 implemented on this branch. Skeptical review: an independent reviewer found no rule breaks and one perf concern, fixed below.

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

## Stages

1. Compiler groundwork (this PR): alias, literals, ranges, typed loops. Perf counts unchanged.
1b. Subscripts: `xs[i]`, `xs[i] = v` and `bytes[i]` take an `Int` or a `UInt` (`MS_CONV_UINT_INDEX` reads the word as an `Int`; a `UInt` above Int's maximum faults like any position past the end). A map key keeps its type. Needed first: no family can switch to `UInt` while a `UInt` cannot index a list.
2. Native signatures: list, Bytes and String natives declared with `UInt`, after the extern-declaration PRs land.
3. Stdlib modules, compiler-guided file by file.
4. `tests/lang`, `bench`, `documentation`, `examples`.
5. `tools/ms1` (names it explicitly).

## Measured

- Instruction counts (`make perf-counts`, same machine, `623dae47` against this change): 22 programs within 0.33% (guard-image +0.33%, guard-http-request-small +0.25%, the rest under 0.1%). Counter loops over `Int` lower to the same MIR.
- A generic `range` must size its list without converting `end - start` to `Int` (it can overflow Int8 to Int32 spans). A variable bounded by a type set now calls the operations the interfaces shared by all its members declare (`add_variable_operations` in `implements.c`), so `range` estimates with `to_float`. `callgrind` on `(0..2_000_000).map(...)` x20: 761,343,672 instructions for the generic range and for a hand-written `Int` loop with `reserve`; the loss is gone.

## Review

- Do nothing: stage 1 alone changes no length type; it exists so stage 2 can land without a checker change. Its value is that `UInt` counters and ranges already work (`for i in 0..n`).
- The reviewer checked `UINT64_MAX` bounds, empty and reversed ranges, `Int` ranges with literal bounds, file sizes and nested `match`: no defects. It asked for a measurement of the `reserve` loss and a fix to a displaced doc comment (fixed).

## Open questions

- Signed saturation (`(i - context).max(0)`) has no UInt spelling; recommendation: write `if i > context { i - context } else { 0 }` first and add a method only if it recurs in stage 3.
- Which types stage 2 converts beyond `List`, `Bytes`, `String`, `CMemory`; recommendation: the same family plus `Set`, `Map`, `Deque`, `Queue`, `BitSet`, `Histogram.count`.

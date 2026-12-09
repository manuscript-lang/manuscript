# Fixed-size arrays everywhere

* Status: **Proposed** (2026-12-08, checked against `7c750833`). Skeptical review 1 rejected the "list with fixed length" form (no `N` parameter, two layouts under one name); this revision follows it.
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction (Chinmay, 2026-12-08): "this should be a real thing we can use everywhere, c ffi just happens to use it"; "arrays should not have heap allocating, that defeats the purpose". Spelling `Array[T, N]` chosen in #8613.

## Summary

- Problem: `Array[T, N]` works only in `extern type` fields; safe code has no inline, fixed-length type.
- Change: `N` becomes a type-level number. `Array[T, N]` is an inline value for any `T`, with one layout everywhere (C layout when `T` is a C value).
- Decision requested: the open questions below.

## Motivation

```
fn main() Void {
	a Array[Int, 3] := [1, 2, 3]
	print(a[1])
}
// a.ms:2:7: fixed-size Array[T, N] is only allowed in extern type fields; use List[T] or CMemory[T]
```

- A board, a 3x3 matrix, an RGB triple or a 16-word block has a fixed length that the type should state and the compiler should check.
- A fixed length gives no-allocation storage and constant bounds checks. `List` always allocates.
- Today the type is a one-off def holding an element and a `uint32` length (`resolver_array`, `check/resolve.c:383`; `MsDef.c_array_len`, `check/types.h:276`). Its methods are hard-coded (`body_c_array_call`, `check/externs.c:203`). That cannot carry a generic `fn sum[N]`.

## Proposed solution

```
type Board {
	cells Array[Int, 9]            // stored inside Board, no second allocation
}

fn sum[N](a Array[Int, N]) Int {   // N is inferred from the argument
	var total = 0
	for x in a {
		total += x
	}
	return total
}

fn main() Void {
	var row Array[String, 3] := ["a", "b", "c"]
	row[1] = "x"
	print(row.length())            // 3
	zeros := Array[Int, 8](fill: 0)
	print(sum(zeros))
}
```

## Detailed design

**Type.** `Array[T, N]` is a generic type with a type argument `T` and a number argument `N` (decimal literal, or a number parameter written `[N]` on a `fn` or `type`). `N >= 1`. Different `N` are different types. A number parameter is bounded by nothing and usable only as a type argument and in `length()`. The parser keeps its existing limit of 1,000,000 elements.

**Layout.** Elements are inline, contiguous, no header. In a record field the array lives inside the record's allocation; in a local it lives in the frame. For C-layout `T` the layout is C's, so one representation serves FFI and safe code. Size is `N * size(T)`.

**Ownership.** Same rules as records, applied to the array as one unit:
- `b := a` and `f(a)` borrow (no copy); `var b = a` and `var` parameters borrow exclusively; storing or returning moves. Only `.clone()` copies, so a large array is never copied by accident.
- An owned element type (`String`, a record, a resource) is released or closed per element when the array dies. Moving a single element out of an array is not allowed; `a.take(i, replacement)` swaps one out (like `List`).
- Passing to `extern fn` follows the existing C-by-value rules, unchanged.

**Construction.**
- A list literal checked against an expected `Array[T, N]` type becomes an array and must have exactly `N` elements. Without an expected type it is a `List`.
- `Array[T, N](fill: v)` clones `v` into each slot (`T` `Clonable`) and moves the original into the last.
- There is no uninitialized array in safe code; `extern type` zero-fill is unchanged.

**Operations** are ordinary stdlib declarations (shape; exact signatures via `ms search` conventions):
```
fn Array[T, N].length() Int
fn Array[T, N].get(i Int) &T?
fn var Array[T, N].set(i Int, value T)
fn Array[T, N].clone() Array[T, N]            // T Clonable
fn Array[T, N].to_list() List[T]              // T Clonable
fn Array[T, N].view() ListView[T]             // borrowed view, length forgotten (Rust's &[T])
```
`a[i]` and `a[i] = v` are bounds-checked and fault like `List`; a constant index outside `0..N` is a compile error. `for x in a` borrows elements. `==` needs `T` `Equal` and the same `N`; `Hashable` likewise.

**Checker.** Type arguments may be number literals or number parameters; unify `N` by value. `Array[T]` with one argument still gets the "use List[T]" hint; the `Array` entries in `resolve.c:88` and `scope_walk.c:282` apply only when no number argument is given.

**Lowering.** MIR gets one array type: element type and length. Index, get and set are bounds check plus address arithmetic; drop is a loop for owned elements, not unrolled. The existing `fn_c_array_*` paths (`lower_c.c`) become this path. Both backends read the same MIR type.

**Large arrays.** Frames follow the existing large-frame rule (`tests/lang/misc/stack-growth-large-frames.ms`); no new cap.

## Stage 2 design: owned elements (inline, no heap)

Verified (`7c750833`+): MIR records are flat by-value aggregates with drop glue generated once in `mir_glue.c` (`design/wiki/compiler/whether-a-type-needs-a-drop-is-decided-once-in-mir.md`). Allowing `Array[String, 2]` today fails in lowering with `Ptr.set needs a C value or C struct` (`lower_c.c` `c_store_val`) because arrays are C-layout byte blocks.

- **Representation.** An array whose element is not a C value lowers to a non-C `MirTypeDef` of `N` uniform fields `e`, in MIR layout (`lower_types.c`, `lower_record`). An array of C values keeps its C layout, so FFI is unchanged. Drop, copy and move glue come from the existing record machinery; no new MIR kind and no change in the backends.
- **Read `a[i]`.** Bounds-check, take the array's storage address, `PtrAdd` by `i * stride` (`mir_type_mem` of the element), load. The result is a borrow of the owner's element, like `List` index; nothing is copied or dropped.
- **Write `a[i] = v`.** Bounds-check, load the old element, store the moved-in `v`, then drop the old element with the element's drop glue. It works on the owner's storage, never a rebuilt aggregate, so unchanged elements are not copied.
- **Drop.** Glue over `N` fields is a loop for uniform fields, not `N` unrolled drops (`mir_glue.c` field walk at the record glue). This is needed before large `N` is usable.
- **Checker.** `a[i]` is a part-of read like `List`; moving one element out is rejected with "use take(i, replacement)".
- **Risks.** The ownership pass (`mir_elab.c`) and verifier must see element stores as drop-old-then-move-in. The `ownership-counts` and `leak_check` fixtures are the gate.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/syntax` | number argument in type args and `[N]` parameters | parse fixtures |
| `src/compiler/check` | number arguments in types and unification; remove `allow_c_array`, hard-coded methods | check fixtures, c-fixed-array-checks |
| `src/stdlib` | `Array` declarations | docs-check, `ms search Array` |
| `src/compiler/own` | per-element drop, no move-out of one element | ownership fixtures |
| `src/compiler/lower`, `mir` | one array type, loop drop | run fixtures, both backends |
| `documentation/core-language/types/collections.md` | new section | doc examples |

## Alternatives considered

- Do nothing: no checked-length type; generics over length impossible.
- List with a fixed length: rejected by review (needs the same `N` parameter, plus a second layout) and by Chinmay (heap allocation).
- Built-in special-case methods for each array type: extends today's hard-coding; rejected under the no-special-casing rule.
- Implicit copy for `Array[Int, 3]`: contradicts "only `.clone()` copies" and hides large memcpys.

## Stages

0. (landed first) Lift the `extern`-only gate for plain-value elements (numbers, `Bool`, arrays); `for` over arrays; reuse the existing inline lowering. Gate: conformance, both backends.
1. (landed) `N` as a type argument: a number or a type parameter, one `Array` row for checker and lowering. Next:  `Array` as a generic with stdlib methods; lowering to the inline MIR type; remove the `extern`-only gate. Gate: `ctest`, conformance, both backends.
2. `fill:`, `clone`, `to_list`, `view`, `==`, constant-index diagnostics, docs.

## Open questions

1. Copy: `.clone()` only, even for `Array[Int, 3]`. Recommend yes.
2. Move one element out: disallow, use `take(i, replacement)`. Recommend yes.
3. Number parameters: only as type arguments and `length()`; no arithmetic on `N`. Recommend yes.
4. Length cap: keep 1,000,000 until a use needs more. Recommend keep.

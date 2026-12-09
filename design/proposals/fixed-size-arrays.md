# Fixed-size arrays everywhere

* Status: **Proposed** (2026-12-08, checked against `7c750833`). Skeptical review 1 rejected the "list with fixed length" form (no `N` parameter, two layouts under one name); this revision follows it.
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: stage 2 first cut (locals and parameters of `String` and record elements) in the owned-array PR; results and record fields follow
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

Skeptical review 2 (2026-12-09) rejected the first draft ("records give drop glue for free"). Verified facts:
- A non-indirect MIR record is an SSA value with one register per leaf; `TypeGet`/`TypeSet` take constant field indexes (`emit_values.c:200-262`). There is no dynamic-index op, and drop/clone are unrolled per field (`mir_expand.c:583-598`, `mir_glue.c:385-396`).
- Existing in-place paths cover constant fields only (`lower_field.c:136-175`); `a[i] = v` today rebuilds and re-stores the whole aggregate (`fn_c_array_set`).
- Values over 16 bytes pass as the address of a copy; `MIR_LAYOUT_MAX_LEAVES` is `1<<20` (`mir_layout.h:124`), so large `N` of `String` cannot be a leaf bag.

Design, therefore a new MIR kind, not a flag:
- `MK_ARRAY(elem, len)`: memory-backed (a frame slot or a field's storage), never a leaf bag; passed by address, which is already how borrows pass.
- New ops `ArrayGet(arr, i)` (borrow of the element, after the checked bound) and `ArraySet(arr, i, v)` (take old element, store new, drop old: the `drop_and_store` order in `lower_field.c:354`).
- Drop and clone glue for `MK_ARRAY` is a loop over the elements (`mir_glue.c`), not unrolled; both backends lower `ArrayGet/Set` to address arithmetic.
- C-value arrays keep today's C-layout path; both paths read the same `Array[T, N]` type.
- Checker: moving one element out is a new diagnostic with the fix "use take(i, replacement)".
- Stage 2 gates: `leak_check`, `ownership-counts`, both backends, a 100k-element `Array[String, N]` fixture.

Placement (compiler-shrink thread, 2026-12-09): `ArrayGet`/`ArraySet`/array drop and clone lower to core ops (`PtrAdd`, `Load`, `Store`, a loop) in `mir_expand.c`/`mir_lower_ops.c`, the place that already simplifies aggregate ops before the backends, so neither backend gets new cases; they move into `mir_legalize` when that lands. The new front end folds the `c_array` paths (`fn_c_array_*`, the `for` array source) into the general array path.

### Stage 2 revision (2026-12-09, after skeptical review 3, recommended by Fable at Chinmay's direction)

Replaces the "array is a raw place" addendum, which review 3 rejected (pure `TypeGet`/`TypeSet`, a post-elaboration return rewrite, no slot rule, unclear moves).

**Representation.** `MK_ARRAY(elem, len)` has a one-word shape, like `def->indirect` records (`mir_layout.c:296`). Ownership is SSA value semantics, as for `List`. Storage is a front-end `Slot` with a byte-size immediate in the entry block; byte-size slots already count in the frame bound and skip promotion (`mir_depth.c:143,442`, `opt_fuse.c:263`). Wide cells are rejected: leaf-driven, capped at 2^20 leaves, whole-cell copy per block edge, no dynamic index.

**Ops** (copy `ListGetU`/`ListSetU`, `mir_ops.def:82,84`; declared effects keep them out of pure CSE, `opt_simplify.c:341`):
- `ArrayGet(a, i)`: READS. Borrow of the element after the checked bound.
- `ArraySet(a, i, v) -> a'`: READS|WRITES|OWNERSHIP. Take old, store new, drop old.
- `ArrayMove(dst, a) -> a'`: READS|WRITES. A move is this op, never a bare `MemCopy`.
All three are `MM_MOVE` in `mir_arg_modes` (`mir_analysis.c:71`), so `consume_args` (`mir_elab.c:184`) consumes the source and the result owns: no new elaborator state.

**Lowering** in `mir_lower_ops.c` next to `lower_list_drops` (`:52`), to `PtrAdd`/`Load`/`Store`/`MemCopy`, before depth marking and elaboration (`:410`). Drop and clone glue is a loop (`mir_glue.c`, request at `:764`). No backend case.

**Results.** The front end gives a function returning an array a leading `ret` pointer parameter (including `MK_FN` types); the callee returns `ArrayMove(ret, local)`, each caller passes its own `Slot`.

**Record fields (as built).** Not the indirect layout: a record stays a leaf-bag value and an array field is one pointer word to a heap block the record owns (`msrt_alloc` in `TypeNew`, in-place overwrite in `TypeSet` and field stores, `Free` in `TypeRelease`; all in the MIR lowering, no backend case). One allocation per record built, none per element; the array bytes are inline in that block, so indexing is address arithmetic. A field cannot be moved out (check error); `Optional`, alternatives, captures and type arguments of arrays stay a compile error. `Array[T, N](fill: v)` is built: the parser reads `Array[T, 3]` in an expression as one array type, `body_array_fill` checks it, and `fn_array_fill` lowers it to a loop (clone into all but the last slot, then move). `==` and hashing are elementwise loops (`lower_array.c`).

**Open, to verify when building:** optimizer position, `opt_lastuse.c:149` on byte-size slots, thread sends of an array (allowed only when the element is sendable).

**PRs.** 1: `MK_ARRAY`, the three ops, glue loops, locals and params. 2: results via `ret`, then record fields. 3: leak and ownership-count tests, 100k fixture, docs.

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

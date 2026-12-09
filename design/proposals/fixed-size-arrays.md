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

### Stage 2 addendum: places, destination passing, record fields (2026-12-09)

The first stage 2 draft left three questions open. This answers them; it needs a skeptical review before code.

**1. An array value is a place.** In MIR a value of `MK_ARRAY` (and of any record that holds one) is one pointer leaf: the address of its storage, never a register bag. Storage is a frame `Slot` (local, temporary) or the field's bytes inside its holder.
- A borrow (`b := a`, `f(a)`, `for x in a`) copies the address, nothing else.
- A move (`var b = a`-then-dead, `f(move a)`, storing into a field) is `MemCopy(dst, src, N*size)` into the destination's storage, and the source is marked moved in the existing move-state dataflow (`mir_elab.c`). A move is a bit copy: owned elements are not cloned, not dropped.
- Drop is the loop glue over the elements, then nothing: there is no `free`, the storage belongs to the frame or the holder.

**2. Results use destination passing.** `fn make() Array[String, 3]` returns into storage the caller owns, as `%sret` already does for wide values (`emit_wide.c`).
- A new step in `mir_lower_ops.c` rewrites a function returning a place type to take a leading `ret` address parameter and return `Void`; `ret v` becomes `MemCopy(ret, v, size)` then `ret`. Each call site passes a fresh `Slot`. The rewrite is MIR to MIR, so neither backend changes.
- One copy per return stays; a later pass may build the value in `ret` directly (same idea as `emit_wide_alias`). Not in this stage.
- The `?` and `match` paths see the same address, so no case needs its own rule.

**3. Record fields.** A record that holds a place type is itself a place type (`mir_is_place`, computed once per type in `mir_layout.c`, recursive through fields).
- Its field offsets come from one rule: fields in order, each at its own alignment, array fields at `elem_align`, size `N*stride` where `stride` is `mir_type_mem(elem).size`. This is the explicit array layout (uniform stride) that the flat leaf layout cannot give.
- `TypeGet`/`TypeSet`/`TypeNew` on such a record lower in `mir_expand.c` to `PtrAdd`, `Load`, `Store` at those offsets, so `board.cells[i]` is address arithmetic. The old register-bag path is unchanged for records with no place field.
- An optional, alternative, closure capture or `List` element of a place type is a compile error with the fix "put it in a record" until a use needs it. Not guessed support.

**Element access.** `ArrayGet`/`ArraySet` lower in `mir_expand.c` to a `BoundsChk` then `PtrAdd(base, i*stride)` and `Load` (borrow) or `Take`, `Drop`, `Store` (set, the `drop_and_store` order). `take(i, replacement)` is `Take` plus `Store`.

**Alternatives.** (a) Heap-allocate with a header: rejected by the owner. (b) Keep the register bag and spill per access: copies the whole array per `a[i]` and cannot hold 100k elements (measured: a 5000-element `Array[Int]` already unrolls 5000 leaves in lowering). (c) A hidden pointer inside the record to a separate slot: not inline, and dangles when the record moves.

**Staged PRs.** 1: `MK_ARRAY`, layout, loop drop/clone glue, `ArrayGet/ArraySet`, destination-passing rewrite, locals/params/results of `String` and record elements. 2: place-type records (fields). 3: leak and ownership-count tests, 100k fixture, docs. Gates as above.

**Skeptical review 3 (2026-12-09): not implementable as written.** Blocking, to fix in the next revision:
- `TypeGet/TypeNew/TypeSet` are declared pure (`mir_ops.def:63-65`) and the optimizer CSEs and forwards them (`opt_simplify.c:339,692`). Place ops need new opcodes with real READS/WRITES effects, and lowering to `PtrAdd/Load/Store` must stay after the optimizer only if those effects are declared.
- Destination passing at `mir_lower_ops.c` runs after drop elaboration and after the last verify (`mir_lower_ops.c:413-441`). Reuse the existing wide-value `%sret` machinery (`emit_wide.c`, `cl_call.c`) or move the rewrite before elaboration.
- Slots need an entry-block frame allocation rule (`mir_depth.c`, `opt_lastuse`, `opt_fuse` rewrite Slots) for loops, `match` arms and `?`.
- A move as `MemCopy` has no source-transfer meaning in `mir_elab.c` (state per SSA value): a double drop is possible. Needs an explicit elaborator rule.
- Non-blocking: say why this is not an `indirect` record on the stack; thread sends of a place; "no backend cases" is optimistic.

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

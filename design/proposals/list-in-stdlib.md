# List as stdlib Manuscript

* Status: **Approved** in direction (2026-12-09, main `84b879ef`; Release numbers on top of PR 8681). Stage 1 is implemented
  here; later stages are not. Skeptical review: sound with changes; its eight findings are applied below.
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Implementation: stage 1 in this PR (`src/stdlib/internal/runtime/raw.ms`, `internal/runtime/list.ms`)
* Direction: Chinmay, 2026-12-09: raw memory in stdlib internals is fine; a std file that allows `ffi` hides it;
  a signature is self-sufficient and `move` is mandatory; MIR stays small and explicit; no special-casing; no perf loss.
  "Indexed is basically an interface? Yeah, that works." "We don't have vec, we have list."

## Summary

- Problem: `List` is built into the checker, 15 MIR ops, the optimizer and both backends.
- Change: `List[T]` becomes a stdlib record over `Ptr[T]`; indexing, literals, `for` and drop go through interfaces.
- Decision: interfaces for indexing approved by the owner; stages below; `Drop` stays std-internal.

## Motivation

- 15 `list.*` MIR ops; about 3.8k compiler lines sit in functions that name them (upper bound, script over
  `MOP_List|MK_LIST|MIR_LIST_|MS_BUILTIN_List`), plus `src/runtime/core/list.c` (673).
- `xs[i]`, `[a, b]` and borrowed `for` work only for `List`, `Map`, `Bytes`, `CMemory` (`check/exprs.c index_expr`).

Measured (callgrind instructions; `StdList[T]` in `@std/internal/runtime/list.ms` is the stand-in until the switch):

| Program | Built-in List | StdList, main | StdList, with PR 8681 |
| --- | --- | --- | --- |
| Release, 2M `Int` appends + 10 sums | 117.5M | 155.5M | 117.5M |
| Release, 300k `String` appends + 20 length sums + drops | 137.9M | not run | 144.2M (+4.6%) |
| Debug, 2M `Int` appends + 10 sums | 217.5M | not run | 1,245M (5.7x) |

- Release needs PR 8681 (addresses as LLVM `ptr`). The `String` gap is one loop-counter instruction per read.
- Debug needs an inliner: `at`, `length`, `push` are calls, each with a flag check and a 3-word record load.
- The `String` row misses the +0.5% gate by one instruction per read (`inc; cmp` against `dec` on the loop counter);
  it must reach the gate before stage 5. Not measured yet (hypotheses): `Drop`, the slot operation, `iterate`,
  literals, sort, fusion, the inliner. Stage 2 is gated on a measurement of each.
- Build time of the stand-in module: within noise (about 1 ms of check). Not measured: the full module, compile time
  and code size per `List[T]` instance, the inliner's Debug compile cost. Thread G's numbers gate stage 4.

## Detailed design

### The type (same 24 bytes as the runtime's `MsList`, so runtime C keeps working during the move)

```manuscript
export type List[T] {
	ptr Ptr[T]? = null
	len UInt = 0
	cap UInt = 0      // 0 with a non-null ptr: a view or static data, never freed
}
```

Rules the spike does not yet follow: a value with `cap` 0 and `len` above 0 is a view (a slice or static data).
`append` and `set` on it copy into a fresh buffer first, as `base/list.c:35` does, `grow` passes null to realloc when
`cap` is 0, and `drop` neither drops its elements nor frees. Growth checks the byte size for overflow.

### Std-internal primitives (`@std/internal/runtime/raw.ms`, effect `ffi`, each one plain MIR op)

| Primitive | MIR |
| --- | --- |
| `raw_size[T]() UInt` | `iconst` (slot size from `mir_type_mem`) |
| `raw_at[T](p Ptr[T]?, index UInt) Ptr[T]` | `imul`, `ptr.add` |
| `raw_view[T](hold p Ptr[T]) &T` | `load` (borrowed) |
| `raw_take[T](p Ptr[T]) T` | `take` (moves out) |
| `raw_put[T](p Ptr[T], move value T) Void` | `put`: the slot owns the value (no drop of the old value) |
| `raw_index(index, length UInt) UInt` | `bounds.chk` |
| unchecked add | `msrt_bits_wrapping_add` exists for `Int` only; a `UInt` form is a stage 2 item |
| `msrt_alloc`, `msrt_realloc`, `msrt_free` | `extern fn` (exist in the runtime) |

```manuscript
fn var StdList[T].append(value T) Void {
	if self.len == self.cap { grow(self) }             // 4, then double: today's policy
	raw_put[T](raw_at[T](self.ptr, self.len), value)
	self.len += 1      // checked today; stage 2 needs an unchecked UInt add (len < cap)
}

fn hold StdList[T].at(index UInt) &T {
	return raw_view[T](raw_at[T](self.ptr, raw_index(index, self.len)))
}
```

### Language additions (none names `List`)

1. Indexing: `x[k]` calls `at`, `x[k] = v` calls `set`, through prelude interfaces met by method shape.
   `interface Indexed[K, V] { hold fn at(key K) &V }`, `interface IndexedSet[K, V] { var fn set(key K, move value V) Void }`.
   `index_expr` loses its five name branches (List, Map, Bytes, CMemory, C arrays).
2. Literals: `[a, b, c]` is an `Array[T, N]` value. Another expected type is built by its
   `from_items[N](move items Array[T, N])`; the default type stays `List[T]`. One allocation, one copy.
   Constant literals stay static data (`ptr` at read-only data, `cap` 0).
3. `for x in xs`: the existing `Iterator` expansion (`while true` over `next()`), no second protocol. `xs.iterate()`
   is a `hold` method returning a look type whose `var fn next() &T?` borrows each element; no allocation.
4. `drop` (implemented): a standard-library record's own `fn move drop() Void` takes the value when its life ends (`MirTypeDef.drop_fn1`, `ms_check_drops`). It is found by method shape and only in bundled
   modules, so no interface is exported; it is separate from `Closeable` (memory, cannot fail). Such a type is
   `Clonable` only through its own `clone()`, and its fields must need no release, so no field can be moved out
   from under `drop`. `clone` and `equals` are bounded method blocks, as `fn Nullable[T Clonable].clone()` is today.
5. Changing a slot in place: `x[k].f = v`, `var e = x[k]` and `x[k] = v` find a slot operation by method shape on
   the receiver's type, `var fn slot(key K) Ptr[V]`, where lowering emits `list.addr` today. It returns a raw
   pointer, so in practice only stdlib types declare it (the `ffi` effect); a user type that wants index places
   writes the same method in a file that allows `ffi`. Rejected: making every `&T` result an address. Some `&T`
   results are computed views returned by value (`msrt_map_keys`), function types carry the convention, and about
   72 stdlib functions would change. Issue 8691 (a `var` binding of a `&T` call result crashes) is fixed separately.

### What still knows the type, and how

- Shape tables (`mir/mir_data.c:500` builds `MS_SHAPE_LIST` from `MK_LIST`; `runtime/std/shape.c` prints and parses
  through it; 19 runtime files take `MsList` with a type descriptor). Rule: a type that implements `Indexed[UInt, T]`,
  `from_items` and `iterate` gets the sequence shape. Until String and Map move, the runtime reads the same 24 bytes.
- Ownership and checker name-ties to remove with stage 4 (thread B owns `own/`): `own/own.c:254,430`, `uses.c:504`,
  `look_stores.c:561-721`, `moves.c:568`, `result_borrows.c:59`, `check/types.c:499,664`, `bodies.c:95,183`,
  `externs.c:67,671` (`list_ptr`), `implements.c:402`, `tooling/lint_terse*.c`, `lint_promises.c:36`.
- Bounds checks: `opt_range.c` proves `i < len` from `list.new` and `list.push` origins today. After the move the
  proof must come from the `len` field load after inlining (Release: LLVM did it in the spike; Debug: unproven).

### Debug speed

A MIR-to-MIR inliner run in every build type: non-recursive callee with no loop and no call. Any size bound comes
from a recorded sweep over conform and the ms1 build, not a guess. Estimated 300 to 400 lines (hypothesis).
The removed C inliner's lesson applies: fault traces must keep every frame (wiki: inlined bodies are scopes).

### What becomes deletable (after `Bytes` and `BytesBuilder` move too: they share the list ops)

| File | Lines | Why |
| --- | --- | --- |
| `mir_ops.def` | 15 ops | `list.*` |
| `lower/lower_list.c` | about 90 of 437 | `fn_list`, `fn_index`, list loops (the rest is Map, text, panics) |
| `lower/lower_native.c`, `lower_for.c` | about 500 of 1,285 | `list_inline`, list edits, list `for` |
| `mir/mir_expand.c`, `mir_verify_types.c`, `mir_glue.c`, `mir_lower_ops.c`, `mir_analysis.c` | about 740 | growth, checks, typing, drop glue |
| `opt/opt_fuse.c` | 807, conditional | list-builder loop fusion; goes only if perf-counts hold without it |
| `opt/opt_sortgen.c`, `opt_sortthunk.c` | 1,069, conditional | needs the driftsort (360 MIR-builder lines) and radix sort rewritten in `.ms` |
| `opt/opt_range*.c`, `opt_probe.c`, `opt_strfuse.c` (pushreserve) | about 400 | list length origins, split views |
| `emit/emit_values.c`, `emit_cl/cl_module.c` | about 175 | backend cases |
| `runtime/core/list.c` | 673 | moves to Manuscript in the last stage |

Firm: about 2,600 C lines. With the conditional rows: about 4,500, for about 1,500 `.ms` lines (list, sorts,
the native bodies of `collections.ms`). Counts are by reading; earlier estimates of this kind ran 3x high.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/stdlib/internal/runtime/raw.ms`, `core/list.ms` | primitives, `List[T]` | conform, count-check, parity harness |
| `src/compiler/check` | interfaces for index, literal, `for`, `Drop` | accept and reject fixtures per interface |
| `src/compiler/lower` | primitive lowering (stage 1); index places through `slot` | fixture dropped when `@std/internal/` imports were banned |
| `src/compiler/check/call_target.c` | a written type argument is the instance (found by `raw_take[T]` in a `T?` result) | `tests/lang/generics/explicit-type-argument-wins.ms` |
| `src/compiler/opt` | inliner; later deletions | Debug perf-counts within +0.5% |
| `src/compiler/emit`, `emit_cl` | delete list cases only | conform-release |

## Alternatives considered

- Do nothing: the 15 ops and their fast paths stay; the 20k target is out of reach (design.md, move 1).
- Smallest version: keep the built-in type and lower its ops to calls of Manuscript functions. Keeps every name-tie
  in the checker; rejected by the "no syntax tied to the name List" rule.
- Fixed method names instead of interfaces for indexing: no bound for generic code to write.
- Cranelift's own inlining for Debug: leaves the flag checks and puts meaning in one backend.

## Stages (each: conform identical, perf-counts within +0.5%, allocations identical)

1. Foundations, List untouched: raw primitives and the `StdList` stand-in with fixtures (this PR); PR 8681; thread G.
2. Inliner, `Drop`, bounded blocks; `StdList` becomes a bench subject. Debug gate passes here.
3. `Indexed`, `IndexedSet`, `slot`, `from_items`, `iterate` for user types; built-ins route through the same lookup.
4. `Bytes` and `BytesBuilder`, then `List[T]`, become stdlib records with the 24-byte layout.
5. Delete the list ops, their `opt/` paths and backend cases. String, Map, Option follow in their own threads.

## Open questions

- `opt_fuse`, range length folding and sort generation key on list ops. Recommendation: stage 5 deletes each only
  when perf-counts hold without it; any that does not hold stays and is reported.
- The disjoint literal index rule (`var xs[0]`, `var xs[1]`) must be restated over `slot` calls.
- The inliner is an exception to design.md move 3; accepted by the overseeing thread, to be gated on Debug perf-counts.

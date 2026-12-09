# Fixed-size arrays everywhere

* Status: **Proposed** (2026-12-08, checked against `7c750833`)
* Authors: Claude for [Chinmay](https://github.com/chinmaymk)
* Implementation: not yet implemented
* Direction (Chinmay, 2026-12-08): "this should be a real thing we can use everywhere, c ffi just happens to use it". Spelling `Array[T, N]` chosen in #8613.

## Summary

- Problem: `Array[T, N]` is accepted only in `extern type` fields, so safe code has no type whose length is fixed and known to the compiler.
- Change: allow `Array[T, N]` for any element type, anywhere a type is written. It is an owned value like `List[T]` with its length in the type.
- Decision requested: the five choices under Open questions.

## Motivation

Today the checker rejects every use outside C structs (`resolver_array`, `src/compiler/check/resolve.c`):

```
fn main() Void {
	a Array[Int, 3] := [1, 2, 3]
	print(a[1])
}
// a.ms:2:7: fixed-size Array[T, N] is only allowed in extern type fields; use List[T] or CMemory[T]
```

- A board, a 3x3 matrix, a block of 16 words or an RGB triple are fixed by nature. With `List` the length is a comment, not a checked fact.
- A known length lets the compiler drop bounds checks for constant indexes and size a frame without a heap allocation (later optimization, not part of this proposal).

## Proposed solution

```
type Board {
	cells Array[Int, 9]
}

fn winner(b Board) Bool {
	return b.cells[0] == b.cells[1] and b.cells[1] == b.cells[2]
}

fn main() Void {
	var row Array[String, 3] := ["a", "b", "c"]   // the expected type makes the literal an Array
	row[1] = "x"
	print(row.length())                            // 3, a constant
	zeros := Array[Int, 8](fill: 0)
	for name in row {
		print(name)
	}
}
```

`Array[T, N]` is a `List[T]` that cannot change length. It reuses the list's ownership, drop, clone, equality and iteration instead of adding a second set of rules.

## Detailed design

**Type.** `Array[T, N]`, `N` a decimal literal of at least 1 (existing parser limit unchanged). `Array[Int, 3]` and `Array[Int, 4]` are different types; there is no conversion between them. `Array[T]` with one argument keeps its "use List[T]" hint.

**Value model.** One owner, like every non-primitive: `b := a` borrows, `move` and storing transfer, `.clone()` copies (when `T` is `Clonable`). Nothing is copied implicitly, even for `Array[Int, 3]`. Elements follow the list rules: owned elements are released with the array, and resource elements close with it.

**Construction.**
- A list literal checked against an expected `Array[T, N]` type becomes an array; its length must equal `N` (existing diagnostic `fixed-size array %T expects %u elements, found %u`). Without an expected type a literal stays a `List`.
- `Array[T, N](fill: v)` builds `N` elements. `v` is cloned for each (needs `Clonable`) and the last slot takes the original.
- There is no uninitialized or zero-by-default array outside `extern type`. Every slot always holds a value.

**Operations** (declared in `@std` source, shown as the user sees them):
```
fn Array[T, N].length() Int                 // constant N
fn Array[T, N].get(i Int) &T?               // like List.get: null when out of range
fn var Array[T, N].set(i Int, value T)      // a[i] = v
fn Array[T, N].to_list() List[T]            // copy
fn Array[T, N].clone() Array[T, N]          // T Clonable
```
`a[i]` and `a[i] = v` are bounds-checked and fault like `List` (`MS_EXIT_ABORT`). A constant index outside `0..N` is a compile error. `for x in a` walks borrowed elements. `==` works when `T` is `Equal`; `Hashable` when `T` is `Hashable`.

**Generics.** `N` is not a type parameter in this proposal. A generic function takes `List[T]` or an interface. `Array[T, N]` with a type-variable `T` works: `type Pair[T] { slots Array[T, 2] }`.

**C interop is unchanged.** In an `extern type` field an array stays inline with C layout and passes by value. Everywhere else it has the list representation. The element rules of `extern type` (sized numbers, C structs) still apply there only.

**Lowering.** Reuse the list object (header, length, elements). `Array` does not use the `c_array_*` byte-slot paths, which stay for `extern`. The length is a compile-time constant for `length()`, constant-index checks and loop bounds. Both backends share this lowering.

**Diagnostics.** Remove "only allowed in extern type fields". New: `Array length must be at least 1`, `cannot compare Array[Int, 3] with Array[Int, 4]`, constant-index out of range with the array type and length.

**Formatter, editor, docs.** Hover shows `Array[Int, 3]`; completion offers the methods above. Document in `collections.md` and trim the C-only sentence in `native-functions.md`.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `src/compiler/check/resolve.c` | accept outside `extern` | `tests/diagnostics/types/c-fixed-array-checks` updated |
| `src/compiler/check` (calls, index) | methods, constant-index check, `fill:` | new check fixtures |
| `src/compiler/lower` (list, call) | array as fixed list; keep `extern` path | `tests/lang/lists/` array fixtures, run on both backends |
| `src/stdlib` | `Array` method declarations | docs-check, `ms search Array` |
| `documentation/core-language/types/collections.md` | new section | doc examples |

## Alternatives considered

- Do nothing: no checked-length type; `Array` stays a C-only word.
- Inline value type (a record with N fields, copied on assign): needs implicit copy rules that contradict "only `.clone()` copies", an unrolled drop per element, and large frames; `Array[String, 1000000]` would be a stack hazard. Rejected for now; a stack-allocation optimization of the list form can reach it later without changing the language.
- `T[N]` suffix and a separate `FixedList` name: rejected by Chinmay in favor of `Array[T, N]`.

## Stages

1. Types, literals, `length`, index, `set`, `for`, with `List`-style drop. Gate: conformance on both backends.
2. `fill:`, `clone`, `==`, `to_list`, constant-index diagnostics, docs.

## Open questions

1. Copy model: owned like `List` (clone to copy), or copy-on-assign like a number? Recommend owned, same as `List`.
2. Literal typing: `[1, 2, 3]` becomes an `Array` only with an expected type. Recommend yes; the alternative is a new literal spelling.
3. `N` as a generic parameter (`fn sum[N](a Array[Int, N])`): defer. Recommend defer.
4. Out-of-range read: `a.get(i)` returns `T?` like `List.get`. Recommend same as `List`.
5. Cap the length at 1,000,000 as the parser does today, or lift it for heap arrays. Recommend keep it until a real use needs more.

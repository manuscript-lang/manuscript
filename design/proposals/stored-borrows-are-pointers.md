# A `&T` kept in a list or a field is a pointer

* Status: **Approved** by the owner as "option A" (2026-12-10, against `main` at `1f83b158`), built in this PR. Skeptical review (independent reviewer, 2026-12-10): go with changes; what each finding became is under Decisions
* Authors: [Claude](https://claude.ai/code)
* Implementation: this PR
* Supersedes / Extracted from: [borrowed-element-lists.md](borrowed-element-lists.md) (shallow copies, review no-go) and decision 0 of [borrowed-fields-and-looks.md](borrowed-fields-and-looks.md) ("`&` is not a checker type"); follows [address-results.md](address-results.md)
* Direction: owner, 2026-12-10: "why can't keys be List[&K]"; "list of references and reference to list are two separate things"; "`&T` is supposed to be a reference". Asked A (`List[&Big]` is its own type holding pointers, and `total(m.values())` into a `List[Big]` parameter is an error) or B (one type, header copies): "yes that's fine" to A

## Summary

- Problem: `List[&V]` is only a spelling. `Map.values()` deep copies every value, and a change through the list is lost.
- Change: `&T` inside a type is a type of its own, stored as a pointer to the part. Text, bytes and interface values stay views.
- Decision requested: none; the owner chose this and the clone rule. The limits that remain are under Known limits.

## Motivation

Verified on `main` (`1f83b158`), `ms run`:

```ms
type Big {
	name String
	items List[Int]
}

fn main() Void {
	var m = Map[String, Big]()
	m["a"] = Big("x", [1])
	var vs = m.values()
	vs[0].items.append(5)
	print(m["a"].items)
}
```

It prints `[1]`: `vs` holds copies, so the change is lost, although `values()` is declared `List[&U]`.

- Measured (`valgrind --tool=callgrind`, Release, 1,000,000 entries of a five-field value, 20 rounds of `for v in m.values()` and `for k in m.keys()`): 3,589,736,208 instructions, of which `slot_copy` glue, `ms_list_clone_desc`, `ms_slot_copy_general` and `msrt_list_clone` are 1,900,000,000 (53%). `collect` (`src/runtime/core/map.c:224`) calls `ms_slot_copy`, "what `.clone()` does" (`src/base/desc.h:105`).
- A `&T` field is a header copy with a `borrowed` bit (`lower_types.c:142`): `type Holder { big &Big }` lowers to `type Holder { big: Big }`.
- The checker cannot tell `List[&K]` from `List[K]` (`resolve.c` keeps `is_ref` only for a function result), so lowering cannot give them two layouts.

## Proposed solution

After this change the program above prints `[1, 5]`, `values()` copies nothing, and this is rejected:

```ms
fn total(xs &List[Big]) Int => 0

fn use(hold m &Map[String, Big]) Int => total(m.values()) // expected List[Big], found List[&Big]
```

A function that only reads either kind takes the elements one at a time, or is written for `List[&Big]`.

## Detailed design

**The type.** `&T` written as a type argument, a field type or a case payload resolves to the built-in type `Ref[T]`, printed `&T`. It is interned like any generic type, so `List[&Big]` and `List[Big]` differ. Normalised when interned, also after substitution: `&T` of text, bytes or an interface is `T` (a view by nature, `lower_ty_is_view`), and `&&T` is `&T`. So `List[&String]` (`split`, `lines`, `chars`) is `List[String]` as today. A `&T` result or parameter keeps its current meaning (`result_ref`).

**A borrow type is a storage type.** No expression and no local has the type `&T`. Where an expression's type would be `&T` at the top level (an element read, a field read, a narrowed nullable, a pattern or `for` binding, a call whose result is a type parameter bound to `&K`), the checker gives it `T` and records `MS_CONV_DEREF` on the node (`body_expr`, one place). So member access, operators, receivers and inference see `T` and need no rule of their own. `&T` survives only inside another type (`List[&T]`, `&T?`, a field), and in a generic body's type parameter.

**Storing** is the one other conversion, `MS_CONV_REF` (`body_convert`, beside `MS_CONV_OPTIONAL_WRAP`): a `T` where `&T` is expected (`Holder(b)`, `out.append(x)`, a `K` argument for a parameter `T` bound to `&K`). The operand must be a place; the ownership pass ties the stored look to its sources (`own/look_stores.c`) and rejects a temporary (`own/borrows.c`), except an argument that only lives for the call.

There is no conversion between `List[&T]` and `List[T]`, or between any two types that differ in a `&` argument.

**Generics.** `&K` is an ordinary type argument. `&K` meets an interface that `K` meets and whose operations only read the receiver (`Equal`, `Comparable`, `to_string`); a bound operation on a `&K` receiver is `K`'s method on the value behind it. `&K` is not `Hashable` (a map or set owns its keys) and not `Clonable`. A method for lists of borrows is written on the receiver `List[&T Bound]`: `fn List[&T Clonable].clone() List[T]` is the deep copy (owner: "clone is always deep copy"), and `sum`, `filter`, `extend`, `sorted` keep the borrows. A lambda written for `K` passes where `fn(&K)` is expected.

**Nullable borrows.** `refs.first()` is a `&Big?`. It narrows with `!= null` and reads as the value; `refs.first() or fallback` takes a plain default and reads through the pointer (`lower_opt_view_through`).

**Ownership.** A type that holds a `Ref` anywhere is a look type (`ms_check_look_record`), so the existing look rules apply. Added:

- A holder borrows from the statement that stores the borrow (`tie_stored`), and from then its owner cannot change, be reassigned or move while the holder is in use. An earlier change is fine unless one loop holds both.
- The owner outlives the holder: storing a borrow of a shorter-lived name, a temporary, a parameter without `hold`, or a closure's parameter is an error.
- A function that keeps a borrow of a parameter in its result or in a `var` parameter writes the parameter `hold x &T`. A result cannot keep a borrow of a value the function owns.
- A change through a stored borrow changes the owner: the owner must be declared `var` in the same function, and the change conflicts with every other borrow of it. A holder that came in as a parameter only reads.
- A function value cannot say what keeps a borrow: a function or method that stores one is called by name, and a call through a function value that stores a borrow is an error. A closure cannot keep or return a borrow of its parameter.

**Lowering.** `Ref[T]` lowers to the typed MIR kind `ref<T>`: one word, no drop, so list natives need no borrowed variants.

- `MS_CONV_DEREF` is a `load T`, or the pointer where an address is wanted. `MS_CONV_REF` is the address of the operand.
- A name stored as a borrow has one address for its whole life: a prescan marks it (`LF_BORROW_STORED`), so a loop item, a match payload and `x := place` bind by address and an immutable owner lives in a cell. A value with no address is an internal error, never a silent copy.
- A function whose result or `var` parameter type holds a `Ref` takes its `hold` parameters by address, on both sides (`lower_held_by_address`).
- A place path through a `&T` element or field steps through the pointer, so `vs[0].items.append(5)` reaches the map.

**Runtime.** One descriptor kind, `MS_KIND_REF`, pointing at `T`'s descriptor: copy is a word, drop is nothing, equality, order and text go through the pointer. `Map.keys` and `Map.values` are written in the standard library over `msrt_map_slots`, `msrt_map_key_at` and `msrt_map_value_at`; the copying `msrt_map_keys`/`msrt_map_values` are deleted.

**Diagnostics.** ``expected List[Big], found List[&Big]``; ``cannot change `bigs` while `out` borrows it``; ``cannot change `h.big.items`: `h.big` is a stored borrow of `b`, which is not declared `var` ``; ``this stores a borrow of the parameter `b` in a place the caller keeps after the call; write `hold b` ``; ``&Big does not satisfy Hashable; a borrow cannot be a map key or a set element``. The fixtures under `tests/diagnostics/ownership/stored-borrow-*.ms` hold the full text.

## Fit with the language

- **Memory model:** removes a hidden deep copy; a borrow is an address everywhere it is written, except the three views.
- **Agent ergonomics:** one rule: `&T` is a reference. The one new error names both fixes.
- **Names and syntax:** no new syntax. `Ref` is internal and prints as `&T`.
- **Platforms:** no platform code.

## Measured benefit

Release builds, `main` against this branch, same machine.

- `vals := m.values()` then an indexed read of two fields, 200,000 five-field values, 20 rounds (`valgrind --tool=callgrind`): 1,432,875,282 instructions on `main`, 787,721,123 here (45% fewer); wall time, median of 9 runs, 0.187 s to 0.117 s.
- Cost: `keys := m.keys()` over `Map[Int, Int]`, 1,000,000 keys read 200 times by index and by `sum()`: 2,596,438,328 instructions on `main`, 3,036,556,332 here (17% more), wall 0.33 s to 0.69 s, because each read follows a pointer. `m.keys().clone()` gives the flat `List[Int]` back.
- `for v in m.values()` was already fused into a map walk and is unchanged (0.42 s and 0.47 s, within noise).
- Compiling `tools/conform-run.ms` to MIR: 982,428,799 instructions on `main`, 971,305,803 here.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `check/resolve.c`, `types.c` | `Ref[T]`, normalisation | `tests/diagnostics/types/list-of-borrows-is-not-list-of-values.ms`, `borrow-is-not-a-map-key.ms` |
| `check/diagnose.c`, `exprs*.c`, `implements.c` | two conversions, look-through, bounds | check fixtures for each rule |
| `own/` | holder ties, outlives, `hold`, change through a borrow, function values | `tests/diagnostics/ownership/stored-borrow-*.ms` |
| `lower/` | `ref<T>` storage, conversions, by-address names, holder ABI | `tests/lang/ownership/stored-borrows-*.ms`, valgrind |
| `runtime`, `base/desc`, `stdlib/collections` | `MS_KIND_REF`; `keys`/`values` in the library; methods on `List[&T]` | run fixtures under valgrind |
| docs, wiki | `references.md`, wiki page | docs-check |

## Compatibility

A program that passes `m.keys()` or `m.values()` of a non-text type to a `List[K]` parameter stops compiling, with the message above. Stdlib and fixtures that do so are changed in this PR and counted in its body.

## Alternatives considered

- Do nothing: the lost change and the 53% stay, against "no hidden copies".
- Shallow copies under one type (option B, [borrowed-element-lists.md](borrowed-element-lists.md)): no deep copy, but an element is still a copy, every list operation needs a borrowed variant, and its review was no-go.
- Pointer layout with `&` erased in the checker: impossible; a callee taking `List[Big]` could not know which layout it got.
- A distinct type without the view rule: tried and reverted 2026-11-25, because `split` results stopped matching `List[String]`. The view rule removes that case.

## Stages

1. Checker type, normalisation, conversions; `ms check` fixtures.
2. Lowering, descriptor, `keys`/`values`, fields; run fixtures and the measurement.
3. Stdlib and fixture migration, docs, wiki.

## Decisions

What the review's findings became:

1. `.clone()` of a `List[&K]` is a `List[K]` (owner).
2. `filter`, `sorted`, `extend` and `sum` on a `List[&K]` keep the borrows. `reversed` and `distinct` are not offered on a list of borrows; `.clone()` first.
3. One rule for numbers: `Map[Int, V].keys()` is `List[&Int]`, not `List[Int]`.
4. Assignment `vs[0] = x` and `h.big = x` rebinds the pointer and never writes through; `sort` and `reverse` rebind.
5. MIR has the typed kind `ref<T>`.
6. A type that holds a `Ref` anywhere is a look type, for inferred bindings, nullables, captures and generic results too.
7. `Holder(m.values()[0])` is a look of `m` (#8769 fixed).
8. A function value cannot return or keep a borrow (owner). An interface operation can return one (owner).
9. `&K` is not `Hashable`: `Map[&K, V]` and `Set[&K]` are errors, because a map or set owns its keys.

## Known limits

- A borrow of text, bytes or an interface value is the value itself, so `List[&String]` is `List[String]` and `xs.append(a)` moves `a`. This predates the change (`own/places.c`).
- A nullable borrow slot (`List[&Big?]`, a field `big &Big?`) takes `null` but not a `Big?` value: there is no conversion from a nullable value to a nullable borrow yet.
- The ownership pass is conservative: a list refilled from another list of borrows is tied to that list too, and two elements of one list count as overlapping.

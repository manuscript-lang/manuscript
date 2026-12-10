# A `&T` kept in a list or a field is a pointer

* Status: **Approved** by the owner as "option A" (2026-12-10, against `main` at `1f83b158`). Skeptical review (independent reviewer, 2026-12-10): go with changes; its eleven findings are under Open questions and Detailed design is not final until the first three are decided
* Authors: [Claude](https://claude.ai/code)
* Implementation: this PR
* Supersedes / Extracted from: [borrowed-element-lists.md](borrowed-element-lists.md) (shallow copies, review no-go) and decision 0 of [borrowed-fields-and-looks.md](borrowed-fields-and-looks.md) ("`&` is not a checker type"); follows [address-results.md](address-results.md)
* Direction: owner, 2026-12-10: "why can't keys be List[&K]"; "list of references and reference to list are two separate things"; "`&T` is supposed to be a reference". Asked A (`List[&Big]` is its own type holding pointers, and `total(m.values())` into a `List[Big]` parameter is an error) or B (one type, header copies): "yes that's fine" to A

## Summary

- Problem: `List[&V]` is only a spelling. `Map.values()` deep copies every value, and a change through the list is lost.
- Change: `&T` inside a type is a type of its own, stored as a pointer to the part. Text, bytes and interface values stay views.
- Decision requested: none; the owner chose this. Two limits are listed in Open questions.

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
fn total(xs List[Big]) Int => 0

fn use(hold m Map[String, Big]) Int => total(m.values()) // expected List[Big], found List[&Big]
```

A function that only reads either kind takes the elements one at a time, or is written for `List[&Big]`.

## Detailed design

**The type.** `&T` written as a type argument, a field type or a case payload resolves to the built-in type `Ref[T]`, printed `&T`. It is interned like any generic type, so `List[&Big]` and `List[Big]` differ. Normalised when interned, also after substitution: `&T` of text, bytes or an interface is `T` (a view by nature, `lower_ty_is_view`), and `&&T` is `&T`. So `List[&String]` (`split`, `lines`, `chars`) is `List[String]` as today. A `&T` result or parameter keeps its current meaning (`result_ref`).

**A borrow type is a storage type.** No expression and no local has the type `&T`. Where an expression's type would be `&T` at the top level (an element read, a field read, a narrowed nullable, a pattern or `for` binding, a call whose result is a type parameter bound to `&K`), the checker gives it `T` and records `MS_CONV_DEREF` on the node (`body_expr`, one place). So member access, operators, receivers and inference see `T` and need no rule of their own. `&T` survives only inside another type (`List[&T]`, `&T?`, a field), and in a generic body's type parameter.

**Storing** is the one other conversion, `MS_CONV_REF` (`body_convert`, beside `MS_CONV_OPTIONAL_WRAP`): a `T` where `&T` is expected (`Holder(b)`, `out.append(x)`, a `K` argument for a parameter `T` bound to `&K`). The operand must be a place; the ownership pass ties the stored look to its sources (`own/look_stores.c`) and rejects a temporary (`own/borrows.c`), except an argument that only lives for the call.

There is no conversion between `List[&T]` and `List[T]`, or between any two types that differ in a `&` argument.

**Generics.** `&K` is an ordinary type argument. `&K` meets an interface that `K` meets and that has no `move` or `var` operation on the receiver (`Equal`, `Comparable`, `Hashable`, `to_string`): a bound operation on a `&K` receiver is `K`'s method on the value behind it. `&K` is not `Clonable` (copying the pointer is free; `.clone()` on the element still clones `K`). A lambda written for `K` passes where `fn(&K)` is expected through the existing adapter (`fn_adapt_function` loads a by-address argument).

**Ownership.** Unchanged in kind: a value whose type contains `&` is a look (`ms_check_look_record`), tied to its sources, which stay frozen while it lives. New: a `var` list of `&T` whose sources are `var` may change an element in place, the rule a `var` bound to a `&T` result has (`ms_own_held_changes`). Keys of a map are never changed through `keys()`.

**Lowering.** `Ref[T]` lowers to `ptr`. A pointer has no drop and copies as a word, so list natives (`append`, `sort`, `reverse`, `pop`) need no borrowed variants: the review finding that sank the shallow-copy design.

- `MS_CONV_DEREF`: a `load T` of the pointer, or the pointer itself where an address is wanted (a place path, a `hold` argument of an address function).
- `MS_CONV_REF`: `fn_borrow_address` of the operand.
- A place path through a `&T` element or field steps through the pointer (`fn_mutable_place_address`), so `vs[0].items.append(5)` reaches the map.
- A record with a `&T` field stores the pointer; the `borrowed` field bit and its glue paths go.

**Runtime.** One new descriptor kind, `MS_KIND_REF`, pointing at `T`'s descriptor: copy is a word, drop is nothing, equality, hash, order and text go through the pointer. `msrt_map_keys` and `msrt_map_values` store `entry + offset`; a map does not rehash while a look of it lives, because it is frozen.

**Diagnostics.** ``expected List[Big], found List[&Big]: a list of borrows is not a list of owners; take the elements one at a time, or declare the parameter `List[&Big]` ``. Storing a temporary keeps the existing "borrows a temporary value" message.

## Fit with the language

- **Memory model:** removes a hidden deep copy; a borrow is an address everywhere it is written, except the three views.
- **Agent ergonomics:** one rule: `&T` is a reference. The one new error names both fixes.
- **Names and syntax:** no new syntax. `Ref` is internal and prints as `&T`.
- **Platforms:** no platform code.

## Measured benefit

Hypothesis until built: the 53% share above goes to one store per entry. `List[&Int]` adds a load per read against `List[Int]`; measured before merge on `for k in m.keys()` over `Map[Int, V]`, and reported in the PR either way.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `check/resolve.c`, `types.c` | `Ref[T]`, normalisation | check fixture: `List[&Big]` against `List[Big]`; `List[&String]` unchanged |
| `check/diagnose.c`, `exprs*.c`, `implements.c` | two conversions, look-through, bounds | check fixtures for each rule |
| `own/` | `var` change through a `&T` element | reject fixture: owner not `var`; key changed |
| `lower/` | `ptr` storage, conversions, place paths | run fixture, Debug and Release, valgrind |
| `runtime`, `base/desc` | `MS_KIND_REF`, `keys`/`values` | unit test of the descriptor; map fixture |
| `stdlib/collections/sorted.ms` | `SortedItem` fields become pointers | existing sorted fixtures |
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

## Open questions

From the skeptical review; 1 to 3 change user-visible behavior and wait for the owner.

1. An owning list. `m.keys().clone()` is the standing idiom (8 chained uses; 271 `keys()`/`values()` calls in stdlib and tests). Recommendation: `.clone()` of a `&K` is a `K` and of a `List[&K]` is a `List[K]`.
2. `filter`, `sorted`, `distinct` need `T Clonable`. Recommendation: on a `List[&K]` they copy the pointers and return `List[&K]`.
3. Numbers. `Map[Int, V].keys()` becomes `List[&Int]` and no longer passes as `List[Int]`. Recommendation: one rule, no number case; the alternative makes `&` of a plain number the number.
4. Assignment `vs[0] = x` and `h.big = x` on a `&T` slot: rebinds the pointer (needs a place), never writes through. `sort` and `reverse` rebind.
5. MIR needs a typed reference kind: a bare `ptr` loses the pointee and collides with by-address arguments in `fn_adapt_function`.
6. The `borrowed` field bit stays for view fields (`SortedItem[String]`), which must not be dropped.
7. "Is a look" becomes type-driven (`Ref` anywhere in the type) for inferred bindings, nullables, captures and generic results; views keep the written path.
8. `Holder(m.values()[0])` returns a look of a dropped list today and reads freed memory (#8769); with pointers it is a look of `m`.
9. A `K` argument to a `hold T` parameter with `T = &K` (`contains`) takes the address for the call; `first() &T?` on a `List[&K]` hands back the pointer, not the slot.
10. Caches: conversion-kind bound (`mod_codec.c`), type codec version, `cache_keys.c`.
11. Do nothing is weaker than stated: `for_each`, `fold` and `entries()` already avoid the list. They do not help code that needs the list, and do not fix the lost change.
- `Map[&K, V]` and `Set[&K]` stay rejected: a key owns its value.
- A function value cannot return a reference (owner, 2026-12-10).

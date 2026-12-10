# A `&T` result is an address

* Status: **Implemented**, with one rule awaiting the owner (2026-12-10, branch `claude/project-thread-z92r5k`): the error in [Open questions](#open-questions)
* Implementation: this PR
* Issue: #8750, #8751, #8752, #8753 (follows #8691)
* Extracted from: [borrowed-results.md](borrowed-results.md), [var-address-of-slot.md](var-address-of-slot.md)
* Direction: "don't we have var that propagates? if box is not var it cannot call var methods on its fields and you can't take var alias unless the function arg says it's var"; "don't derive anything from body"; "`&T` is supposed to be a reference" (owner, 2026-12-09 and 2026-12-10)

## Summary

- Problem: a `&T` result came back as a copy of the value's header, so a `var` bound to it had no owner to change.
- Change: a function with a body and a `&T` result returns the address of the part.
- Decision requested: the one new rejection in Open questions.

## Motivation

On `main` (`786af5a3`) the call returns three words by value, and the change is refused:

```ms
type Box {
	items List[Int]
}

fn hold Box.list() &List[Int] => self.items

fn main() Void {
	var b = Box([1])
	var xs = b.list()
	xs.append(2) // main: "cannot change `xs` in place: ... a value with no place behind it"
	print(b.items)
}
```

`ms build --emit mir` on `main` prints `fn @list(%0: Box) -> list<int> ret_borrowed`: the list header is copied out. A change through that copy would grow a buffer its owner still points at (#8691), so `main` rejects it, and the `var` rule the language already has for parameters cannot reach through a call.

## Proposed solution

The same program prints `[1, 2]`. `xs` is a name for `b.items`. When `b` is not `var`, the change is an error that names `b`.

## Detailed design

### Which functions return an address

Read from the signature alone: a function or method that has a Manuscript body and whose written result is `&T` or `&T?`. Three kinds of result stay a value, because the reference itself is more than an address:

- `&String` and `&Bytes`: a pointer and a length, which may name a range of another text (`trim`, `view`).
- `&I` for an interface `I`: a pointer to the value and its method table, made where a value is seen as `I`.
- A declaration with no body (`extern`, `{ ... }`) and a result wrapped in a Result (`&T!`).

### What is compiled

One function per instance. It takes every parameter it does not consume by address and returns a `ptr`; `null` in a `&T?` result is a null address.

```text
fn @list(%0: ptr) -> ptr { %1 = ptr.field Box.items %0; ret %1 }
fn @list.read(%0: Box) -> list<int> ret_borrowed { %1 = ptr.of %0; %2 = call @list(%1); %3 = load %2; ret %3 }
```

`@list.read` is the reader: a generated adapter with the old by-value signature, internal linkage, and no body of its own. Every call that only reads goes through it, so interface tables, function values and the existing "take from a temporary" paths are unchanged. `ptr.of` is the address a by-value parameter already has behind the pointer it was passed by, so the reader copies nothing.

Inside an address function, each way a body names its result gives an address: a field (`ptr.field`), a list entry (`list.addr`), a `match` arm's binding (`ptr.alt`, new), `if x := result`, a local bound to any of those, a nullable part or local (null address when absent), `a or b`, a loop item of a held list, and a call to another address function.

### Binding a `var` to the call

`var x = f(a)` where `x` is later changed in place makes `x` the returned address. Three rules, all checked:

- The owner must be changeable where the binding is made. `MS3000`: ``cannot change `xs` in place: it borrows a part of `b` through `b.list()`, and `b` is an immutable binding; declare it `var b` ``. The same text names a parameter that is not `var` or a method that is not `fn var`.
- While `x` is used, its owner is borrowed exclusively (the existing overlap check, #8753).
- When the receiver is named at its last use and the call answers its payload (`r.get()`), `x` takes the payload and owns it, as on `main`.

### Results that cannot be an address

`MS3000`, new: a `&` result read out of a call that hands back a value.

```ms
type Person {
	tags List[String]
}

fn through(f fn(hold &Person) &List[String], hold p &Person) &List[String] {
	return f(p)
}
```

``a `&` result is the address of a part of a `hold` argument, but the call `f(...)` at 6:9 hands its result back as a value, so this function has no address to return``. A function value cannot return a reference. The same error covers a field read out of a value that carries borrows (`entry := m.floor(k); return entry.key`). An interface operation written `&T` does return the address, as a function does, so `return t.tag_list()` through an interface is accepted.

### Layout

A nested value now sits in its enclosing value exactly as it sits alone: at one offset, with its own layout (`MirShape.offsets`). Before, the leaves of a case's fields were regrouped by kind, so a field inside a case had no single address. `mir_alt_field_place` gives the offset `ptr.alt` adds.

## Fit with the language

- **Memory model:** one owner, borrow by default. A borrow result is now the borrow, with no copy of the header in between; `var` propagates through it as it does through a parameter.
- **Agent ergonomics:** both new errors name the owner or the call and say the one edit that fixes it.
- **Names and syntax:** none added.
- **Platforms:** no platform-specific mechanism.

## Measured benefit

Same machine, `main` at `786af5a3`, Release builds.

- Suite programs `objgraph`, `exprparse`, `graph`, `hashing`, `sortrecords`, `grep` under `valgrind --tool=callgrind`: instruction counts within 0.05% of `main` (for example `exprparse` 6,610,075,223 and 6,610,075,939).
- A loop of 20M iterations over eight `&T` reads: 2.93 billion instructions against 3.00 billion on `main`; best of five 341 ms against 343 ms. Before `ptr.of` the reader copied its argument and the loop took 535 ms.
- Debug builds (Cranelift inlines nothing, so `opt_leafinline` copies the reader into its callers): 17 suite programs between 0.80 and 1.08 of `main` on a noisy machine, with `exprparse` at 10,611,480,620 instructions on both and `logstats` at 522.7M against 527.8M. The same loop of `&T` reads is slower in Debug: best of five 1.92 s against 1.42 s, because a body with a local of a nullable part is no longer small enough to be copied in.
- Cold build of `tools/conform-run.ms`, median of five: Debug 5.4 s against 5.8 s, Release 5.0 s against 4.9 s.

## Components touched

| Component | Change | Test |
| --- | --- | --- |
| `own/places.c` | which calls return an address; the last-use take | `tests/lang/ownership/address-result-of-a-dying-owner-is-taken.ms` |
| `own/look_stores.c`, `own/borrows.c` | owner must be `var`; value results stay rejected | `tests/diagnostics/ownership/var-of-address-result-needs-var-owner.ms`, `var-held-result-changed-in-place.ms` |
| `own/result_borrows.c` | the carried-borrow error | `tests/diagnostics/ownership/address-result-read-from-carried-borrow.ms` |
| `lower/lower_place.c`, `lower_func.c` | address functions, readers, aliases | `tests/lang/ownership/address-results-of-every-body-shape.ms` |
| `mir/mir_layout.c` | nested values keep their own layout | `ctest` layout and data tests, `conform` |
| `mir` ops, both back ends | `ptr.alt`, `ptr.of` | `conform` (Debug and Release) |
| `opt/opt_leafinline.c`, `opt_simplify_fold.c`, `opt_lastuse.c` | Debug copies readers in; `load (ptr.of v)` is `v`; an address keeps its value in use | `tests/unit/opt_leafinline_unit.c`, `tests/checks/ownership-counts/`, `tests/lang/ownership/address-result-read-in-a-loop-keeps-its-owner.ms` |
| `stdlib/collections/sorted.ms` | `SortedSet.floor` and `ceiling` return the member itself | `tests/lang/stdlib/sorted.ms` |

## Compatibility

Programs that only read `&T` results compile as before. Newly accepted: in-place change through a `var` bound to an address call. Newly rejected: that change when the owner is not `var`, and the shape in Open questions. No fixture needed either rejection lifted.

## Alternatives considered

- Do nothing: `var x = b.list()` stays an error and #8750 stays open.
- A second, address-returning copy of each such function beside the by-value one: built first, rejected by the owner ("looked like a second copy"); the reader replaced it.
- Decide per body whether a function can return an address: rejected by the owner ("don't derive anything from body").
- Load at each call site instead of a reader: broke the paths that take a payload out of a temporary (`tools/conform/corpus.ms:246`, "this value would be copied implicitly").

## Future directions

A `&T` kept in a field or as a list element (`List[&K]` from `keys()`) is still a value. The checker has no type for `&T`: `List[&K]` and `List[K]` are one type to it, so those need `&T` to become a type first. That is its own proposal.

## Open questions

- A `&` result read out of a value-returning call compiled on `main` and is now the error above. In the fixtures only `SortedSet.floor` and `ceiling` had the shape; both now return the member itself. Recommendation: accept the error until stored and indirect borrows are addresses too.

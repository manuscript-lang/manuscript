# A parameter takes its argument unless it is written `&T`

* Status: **Direction from Chinmay 2026-12-10, implementing**
* Authors: [chinmaymk](https://github.com/chinmaymk)
* Supersedes: the "a parameter borrows unless it says `move`" rule of [argument-modes-in-signatures](argument-modes-in-signatures.md)
* Direction: Chinmay: "let's make `&` spelled out in args for a function, passing a concrete type moves it, similar to Rust"; "passing a concrete type to a reference is fine, but you cannot pass a reference where a concrete type is expected"; "keep `move` only for instance methods that consume the whole type."

## Summary

- Problem: the unmarked parameter was a borrow, so the common spelling hid the cheap case and `move` had to be written on every parameter that keeps its argument. A reader could not tell from `fn f(x T)` whether `x` survives the call.
- Change: `x T` takes the argument (a move), `x &T` borrows it read-only, `var x &T` changes it in place (Chinmay: "lets keep it explicit, var should also have a &"; `var x T` is an error), `hold x &T` says the result keeps using it. Call sites are unchanged.
- Decision requested: none; this records the owner's direction and the edges the implementation had to choose.

## Rules

1. `fn f(x T)` moves the argument in. After the call the caller's name is dead unless `T` is plain.
2. `fn f(x &T)` borrows. The body may read `x`, not keep, return or hand it on to an owning parameter.
3. An owned value may be passed where `&T` is expected (the call borrows it). A borrow may not be passed where the callee takes ownership: write the callee's parameter `&T`, make the caller's parameter by-value, or `.clone()`.
4. A plain value (`Int`, `Float`, `Bool`, `Ptr`, `ConstPtr`, `CFn`, `Decimal`, payload-free or plain-payload enums, `T?` of those) copies. `&` on it is an error ("a plain value that copies, so there is nothing to borrow").
5. `hold` needs `&` (`hold x &T`); `var hold x T` stays as before. A `var` parameter is never `&`.
6. `move` stays on a receiver that consumes it (`fn move T.close()`), on function-typed parameters the callee keeps or returns, and on bundled `extern fn` parameters (what C gets is borrowed unless `move`). A written `move` on any other parameter is an error naming the new spelling.
7. Function types and interface operations carry the same marks: `fn(T) Int` takes, `fn(&T) Int` borrows. A function that only reads may stand in for one that takes; the reverse is an error, as before. Modes of plain types are normalised, so `fn(Int)` is `fn(move Int)`.

```
fn archive(cart Cart, var history &List[Cart]) Void { history.append(cart) }   // cart moves in
fn summary(cart &Cart) String { return cart.owner }                           // cart stays with the caller
fn first(hold xs &List[Item]) &Item? { return xs.get(0) }                      // the result keeps using xs
fn area(w, h Int) Int { return w * h }                                        // scalars copy: no &
```

## Alternatives considered

- Keep borrow as the default and only rename: leaves the hidden-cost spelling the owner wants gone.
- `move` on every owning parameter and `&` on none (status quo): `move` carries most of the text in signatures and says nothing the type does not.
- Make `&T` a type-level reference at the top of a parameter: collides with the sibling work that makes stored and indirect `&T` real addresses; keeping `&` a parameter mode (stripped from the type) leaves `List[&T]` and fields untouched.
- Infer plainness for records in the checker: needs the ownership layer's class, so `own/borrow_marks.c` diagnoses `&` on a plain type for functions, interface operations and function types after checking.

## Implementation

- Parser (`parse_type.c`): `param_mode` reads `&`, `var`, `hold`, `move`, clears `is_ref` on the type and records `MsParam.borrowing`; extern and callback exceptions.
- Check (`types.c`): `ms_ty_param_flags` drops `MOVE` for plain types when interning, substituting and unifying, so equal modes compare equal.
- Ownership (`own/borrow_marks.c`): the `&` on plain type error for every written parameter list; `report_borrowed` wording; `name_would_copy` for natives (`Bytes`, `Map`, `BigInt`) so a borrow handed to an owning parameter is caught.
- Lowering: vtable thunks release the shell of a moved interface `Self` argument (`lower_vtable.c`); `target_params` and `lower_iface` read modes from the instance.
- Migration: every `.ms` file and Markdown fence rewritten by the compiler's own positions (unmarked non-plain parameters gained `&`, `move` removed); fixtures re-recorded.

## Evidence

Measured on the same machine against `1f83b158`: kernels and competence benchmarks equal within noise (medians of 15 runs; compile time 0.55 s before and after); guard allocation and copy counts pass `--fail-over 3`.

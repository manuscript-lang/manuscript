+++
title = "Static verification"
weight = 9
+++

# Static verification

Manuscript verifies data invariants, state-machine transition laws, and symbolic properties at compile time during `ms check`. `verify "name" { ... }` blocks are stripped before code generation (zero runtime cost), and `invariant()` / `transition(next)` are ordinary pure Manuscript methods checked statically rather than invoked at runtime, with helpers imported from `@std/test/verify.ms`.

## Type invariants and transition laws

Declare `fn T.invariant() Bool` beside a `type` to state a condition every valid value of `T` satisfies. Declare `fn T.transition(next T) Bool` (`self` is the pre-state and `next` is the post-state) to state legal state changes across every `fn var T.*` method.

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

enum HoldStatus {
	Authorized
	Captured
	Voided
}

type PaymentHold {
	authorized_cents Int
	captured_cents Int = 0
	refunded_cents Int = 0
	status HoldStatus = HoldStatus.Authorized
}

fn PaymentHold.invariant() Bool {
	return (
		self.authorized_cents > 0
		and self.captured_cents >= 0
		and self.captured_cents <= self.authorized_cents
		and self.refunded_cents >= 0
		and self.refunded_cents <= self.captured_cents
		and (self.status != HoldStatus.Authorized or self.captured_cents == 0)
		and (self.status != HoldStatus.Voided or self.captured_cents == 0)
		and (self.status != HoldStatus.Authorized or self.refunded_cents == 0)
	)
}

fn PaymentHold.transition(next PaymentHold) Bool {
	return (
		next.authorized_cents == self.authorized_cents
		and next.captured_cents >= self.captured_cents
		and next.refunded_cents >= self.refunded_cents
		and (
			self.status == next.status
			or (self.status == HoldStatus.Authorized and next.status == HoldStatus.Captured)
			or (self.status == HoldStatus.Authorized and next.status == HoldStatus.Voided)
		)
	)
}

fn var PaymentHold.capture(amount_cents Int) Void! {
	if self.status != HoldStatus.Authorized {
		return error(Error("hold is not authorized"))
	}
	if amount_cents <= 0 or amount_cents > self.authorized_cents {
		return error(Error("invalid capture amount"))
	}
	self.captured_cents = amount_cents
	self.status = HoldStatus.Captured
}

fn new_hold(authorized_cents Int) PaymentHold {
	require(authorized_cents > 0)
	return PaymentHold(authorized_cents: authorized_cents)
}

verify "capture preserves hold invariants" {
	var hold = given[PaymentHold]()
	amount := given[Int]()
	require(hold.invariant() and amount > 0)

	if hold.capture(amount).is_ok() {
		prove(hold.captured_cents == amount)
		prove(hold.captured_cents <= hold.authorized_cents)
	}
}

fn main() Void {
	return
}
```

`ms check` proves that every value of a type with laws satisfies them, wherever the value comes from:

- **Building (`MSV010`):** a value whose type defines `invariant()` is built only in a `verify` block, a method of its type, or a function that returns it (`T`, `T?` or `T!`), like `new_hold` above. The verifier proves `invariant()` for every value such a function builds, assuming its `require(...)` lines; verified callers prove those lines, and other callers hit the runtime check. A `Data` generic that returns the type (`parse[PaymentHold](text)`) is refused, since it builds values without the constructor: decode a plain type, then call the constructor function.
- **Changing (`MSV005`):** a part of a value with laws (a field, or anything reached through one) changes only inside `fn var T.*` through `self`, including writes through nested types and `var` borrows such as `hold.items.append(x)`. Changing the whole value through its own methods is always allowed. A `verify` block may change parts directly, since it follows every call on the state it actually has.
- **Methods:** every `fn var T.*` method assumes `self.invariant()` on entry and proves `self.invariant()` and `self.transition(next)` on every exit, including early `?` error returns.
- Use `export opaque type` to also hide field reads and construction across module boundaries.

## `verify` blocks and `@std/test/verify.ms`

A `verify "name" { ... }` block has the same header form as `test "name" { ... }` and is stripped before code generation (zero runtime cost). Import its three helpers from `@std/test/verify.ms`:

- `given[T]()` introduces a fresh symbolic owned value of static type `T` (`Int`, sized integers, `Float`/`Float32`/`Float64`, `Bool`, `String`, plain `enum`, `T?`, `T!`, `List[T]`, `Set[T]`, `Map[K, V]`, or a data `type` of those). Calling `given[T]()` outside a `verify` block is error `MSV001`; calling it on a handle or non-data type is error `MSV006`.
- `require(condition)` filters symbolic inputs inside a `verify` block, or declares a precondition when placed at the top of an ordinary function (before other statements): callers inside verified code must prove it, and unverified callers still hit the runtime guard. Writing `require(...)` mid-function is error `MSV003`.
- `prove(condition)` asserts that `condition` holds on every reachable execution path (`MSV002` if used outside a `verify` block).

## Purity, vacuity, and counterexamples

- **Pure only (`MSV004`):** `invariant()`, `transition(next)`, and `verify` blocks must call only pure functions (no ambient or custom effects, no dynamic interface methods or user function values, and no direct recursion inside `invariant()` or `transition()`).
- **Vacuity check (`MSV007`):** `ms check` rejects unsatisfiable `invariant()` methods or contradictory `require(...)` assumptions so a proof cannot pass vacuously.
- **Counterexamples (`MSV008`) and unverified obligations (`MSV009`):** `ms check` lowers `verify` blocks, `invariant()` / `transition(next)`, `fn var T.*` methods, and their transitive callees (including generic instantiations, closures, and pure `@std` methods) to MIR and discharges verification conditions via the bundled `z3` binary (`<prefix>/lib/ms/bin/z3`, overridable via `MS_Z3`) with a deterministic `rlimit`, printing concrete failing inputs when a proof fails (`MSV008`). The MIR verifier shares `compiler/lower` with codegen and models bounded integers (each sized integer type's range; overflow of a checked operation, division by zero and `Int.MIN / -1` are proof obligations, as they fault at runtime; truncating `/` and `%`; unchecked operations wrap), IEEE-754 `Float`/`Float32`/`Float64`, `Bool`, `String` (as bytes, so `length()` and `<` match the runtime; including `f"..."` interpolation and string methods), plain `enum`, `Optional`, `Result`, data `type` structs (including constructor `invariant()` checks and nested field updates), `List[T]` (with index bounds checks and higher-order methods like `contains`, `all`, `any`), insertion-ordered `Map[K, V]` (including `keys()` and `values()`) and `Set[T]`, `match`, `if v := res`, destructuring, and `while`/`for` loops (bounded unrolling up to 16 iterations with an unwinding check). Any unmodeled C runtime primitive or branch, law on a generic type, solver timeout (`unknown`), or missing `z3` binary fails the whole method, function or `verify` block loudly with `MSV009` rather than passing silently.
- **Interfaces and generics:** Generic functions and methods monomorphize and verify concretely per instantiation. Dynamic interface calls are rejected in verified code (`MSV004`).
- **Specification summary:** Run `ms map <file or ms.toml> --view spec` to print a compact audit view of every `invariant()`, `transition(next)`, `verify` block, and effectful declaration in the project.

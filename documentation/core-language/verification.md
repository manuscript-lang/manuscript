+++
title = "Formal verification"
weight = 85
+++

# Formal verification

Manuscript programs lower to a 30-operation MIR with a direct formal semantics in Lean 4 (`lean/Manuscript/`). You can write machine-checked proofs alongside ordinary code using `verify` blocks, type laws (`invariant()` and `transition(next)`), and `@std/test/verify.ms`.

`verify` blocks are checked statically and stripped from compiled executables, so they add zero runtime cost.

## Commands

- `ms check --only verify <file.ms|ms.toml> [--in <text>]` checks structural verification rules (`MSV001`–`MSV006`, `MSV010`), emits Lean 4 obligations, and verifies them with `lake env lean` when Lean 4 is installed.
- `ms build <file.ms|ms.toml> --emit lean [--in <text>] [-o Verify.lean]` writes the complete Lean 4 MIR module, lifted functions, proof obligations, and `verifyReport` (Proven / Assumed / Unverified status per function) without requiring Lean 4 to be installed.

## Proof blocks (`verify`)

Import `given`, `require`, and `prove` from `@std/test/verify.ms` and write top-level `verify "name" { ... }` blocks:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

fn clamp(x, lo, hi Int) Int {
	if x < lo {
		return lo
	}
	if x > hi {
		return hi
	}
	return x
}

verify "clamp stays within bounds" {
	x := given[Int]()
	lo := given[Int]()
	hi := given[Int]()
	require(lo <= hi)
	r := clamp(x, lo, hi)
	prove(r >= lo and r <= hi)
}
```

- `given[T]()` introduces an arbitrary symbolic value of type `T` (must be a data type without `Closeable` resources or opaque handles; `MSV006`).
- `require(cond)` assumes a precondition. Inside a regular function, `require(...)` must appear at the top of the body before other statements (`MSV002`); at runtime it panics if violated.
- `prove(cond)` asserts a property for all symbolic inputs that satisfy the preceding `require(...)` assumptions. `given` and `prove` are allowed only inside `verify` blocks (`MSV001`).

## Type invariants and transitions

Define `fn T.invariant() Bool` to declare an invariant that every value of type `T` must maintain, and `fn T.transition(next T) Bool` to declare a relation that every `fn var T.*` method must preserve from `self` to `next`:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
type PaymentHold {
	amount Int
	captured Int
	released Int
}

fn PaymentHold.invariant() Bool {
	return self.amount >= 0 and self.captured >= 0 and self.released >= 0 and self.captured + self.released <= self.amount
}

fn PaymentHold.transition(next PaymentHold) Bool {
	return next.amount == self.amount and next.captured >= self.captured and next.released >= self.released
}

fn new_hold(amount Int) PaymentHold? {
	if amount < 0 {
		return null
	}
	return PaymentHold(amount: amount, captured: 0, released: 0)
}

fn var PaymentHold.capture(delta Int) Bool {
	if delta < 0 or delta > self.amount - self.captured - self.released {
		return false
	}
	self.captured = self.captured + delta
	return true
}
```

When a type declares `invariant()` or `transition(next)`:

- Every constructor function returning `T`, `T?`, or `Result[T]` must establish `invariant()` on any returned `T`.
- Every `fn var T.*` method must preserve `invariant()` and satisfy `transition(next)` whenever its `require(...)` preconditions hold.
- External code cannot mutate a law-bearing type's fields directly (`MSV005`) or construct an invariant type outside its own methods, constructor functions, or `verify` blocks (`MSV010`).
- `invariant()`, `transition(next)`, and `verify` blocks must be pure (no impure `extern` calls; `MSV004`) and use exact signatures (`MSV003`).

## Counted loops and unbounded proofs

Simple counted `for i in 0..n` and `while i < n` loops with checked accumulators lift to Lean 4 `Manuscript.runLoop` and discharge automatically by induction (`runLoop_counted_up_linear`) without unrolling:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

fn sum_n(n Int) Int {
	require(n >= 0 and n <= 1000000)
	var total = 0
	for i in 0..n {
		total = total + 1
	}
	return total
}

verify "sum_n equals n" {
	n := given[Int]()
	require(n >= 0 and n <= 1000000)
	prove(sum_n(n) == n)
}
```

For general loops or custom invariants, emit the Lean file with `ms build --emit lean -o Verify.lean` and write an interactive Lean 4 proof against `Manuscript.Exec` and `Manuscript.Loop.runLoop_ind` / `counted_up_fault_free` / `list_loop_fault_free`.

## Diagnostics

| Code | Meaning |
| --- | --- |
| `MSV001` | `given[T]()` or `prove(...)` called outside a `verify` block |
| `MSV002` | `require(...)` appears after executable statements in a function body |
| `MSV003` | `invariant()` or `transition(next)` has an invalid signature |
| `MSV004` | Impure `extern` call inside `verify`, `invariant()`, or `transition(next)` |
| `MSV005` | Direct field mutation on a law-bearing type outside its own `fn var T.*` methods |
| `MSV006` | `given[T]()` used on a non-symbolic, opaque, or `Closeable` resource type |
| `MSV008` | Lean 4 failed to discharge a generated proof obligation |
| `MSV009` | Lean 4 / `lake` process failed to start |
| `MSV010` | Construction of an `invariant()` type outside constructors, its own methods, or `verify` blocks |

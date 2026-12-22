+++
title = "Formal verification"
weight = 85
+++

# Formal verification

Manuscript programs lower to a 30-operation MIR with a direct formal semantics in Lean 4 (`lean/Manuscript/`). You can write machine-checked proofs alongside ordinary code using `verify` blocks, type laws (`invariant()` and `transition(next)`), and `@std/test/verify.ms`.

`verify` blocks are checked statically and stripped from compiled executables, so they add zero runtime cost.

## Commands and Lean 4 setup

- `ms check --only verify <file.ms|ms.toml> [--in <text>]` checks structural verification rules (`MSV001`–`MSV006`, `MSV010`), emits Lean 4 obligations, and verifies them with `lake env lean` when Lean 4 is installed.
- `ms build <file.ms|ms.toml> --emit lean [--in <text>] [-o Verify.lean]` writes the complete Lean 4 MIR module, lifted functions, proof obligations, and `verifyReport` (`Proven` / `Assumed` / `Unverified` status per function) without requiring Lean 4 to be installed.

To run proofs locally, install `elan` and the Lean toolchain pinned in `lean/lean-toolchain` (`leanprover/lean4:v4.37.1`):

```sh
curl -sSf https://raw.githubusercontent.com/leanprover/elan/master/elan-init.sh | sh -s -- -y --default-toolchain none
export PATH="$HOME/.elan/bin:$PATH"
elan toolchain install leanprover/lean4:v4.37.1
```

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

- Every constructor function returning `T`, `T?`, or `T!` must establish `invariant()` on any returned `T`.
- Every `fn var T.*` method must preserve `invariant()` and satisfy `transition(next)` whenever its `require(...)` preconditions hold.
- External code cannot mutate a law-bearing type's fields directly (`MSV005`) or construct an invariant type outside its own methods, constructor functions, or `verify` blocks (`MSV010`).
- `invariant()`, `transition(next)`, and `verify` blocks must be pure (no impure `extern` calls; `MSV004`) and use exact signatures (`MSV003`).

## Loops and mutating methods

Counted `for i in 0..n`, `for i in a..b`, `while i < n`, `while i <= n`, `while i > 0`, stepped, multi-accumulator, nested, early-exit (`runLoopBreak`), and slot-mutating loops (mutating `List`, `Set`, or `self` fields inside `fn var` methods) lift to Lean 4 `Manuscript.runLoop` / `Manuscript.runLoopBreak` and discharge automatically by closed-form induction without unrolling:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

fn nested_grid_sum(n, m Int) Int {
	require(n >= 0 and n <= 1000 and m >= 0 and m <= 1000)
	var total = 0
	for i in 0..n {
		for j in 0..m {
			total = total + 1
		}
	}
	return total
}

fn copy_list(xs List[Int]) List[Int] {
	var out List[Int] = []
	for x in xs {
		out.append(x)
	}
	return out
}

verify "nested loop and list copy" {
	n := given[Int]()
	m := given[Int]()
	xs := given[List[Int]]()
	require(n >= 0 and n <= 1000 and m >= 0 and m <= 1000)
	prove(nested_grid_sum(n, m) == n * m)
	len := xs.length()
	out := copy_list(xs)
	prove(out.length() == len)
}
```

## Symbolic collections

`List[T]`, `Bytes`, `String`, `Set[K]`, and `Map[K, V]` lift symbolically (`Manuscript.Collections`) with algebraic `contains`, `get`, `add`, `remove`, `length`, and `foldl` laws. You can prove cross-collection invariants on stateful types:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, prove from "@std/test/verify.ms"

type Registry {
	keys Set[Int]
	entries Map[Int, Int]
}

fn Registry.invariant() Bool {
	return self.keys.length() == self.entries.length()
}

fn new_registry() Registry {
	return Registry(keys: Set[Int](), entries: Map[Int, Int]())
}

fn var Registry.register(id, value Int) Bool {
	if self.keys.contains(id) or self.entries.contains(id) {
		return false
	}
	self.keys.add(id)
	self.entries.add(id, value)
	return true
}

verify "register inserts into both set and map" {
	id := given[Int]()
	val := given[Int]()
	var reg = new_registry()
	added := reg.register(id, val)
	prove(added)
	prove(reg.keys.contains(id))
	prove(reg.entries.contains(id))
	prove(reg.keys.length() == 1)
}
```

## Closures and closed-world interfaces

Closures with captured environments and module-scoped `interface` implementations lift directly to Lean 4, proving postconditions across every concrete implementor in the module:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

interface Scorer {
	fn score(x Int) Int
}

type FlatBonus {
	bonus Int
}

fn FlatBonus.score(x Int) Int {
	require(x >= 0 and x <= 100000 and self.bonus >= 0 and self.bonus <= 100000)
	return x + self.bonus
}

type DoubleScore {}

fn DoubleScore.score(x Int) Int {
	require(x >= 0 and x <= 100000)
	return x + x
}

fn apply_twice(f fn(Int) Int, x Int) Int {
	return f(f(x))
}

verify "closure and closed-world interface" {
	x := given[Int]()
	k := given[Int]()
	require(x >= 0 and x <= 1000 and k >= 0 and k <= 1000)
	add_k := fn(v Int) Int => v + k
	prove(apply_twice(add_k, x) == x + k + k)

	b := FlatBonus(bonus: k)
	d := DoubleScore()
	prove(b.score(x) >= x)
	prove(d.score(x) >= x)
}
```

## Custom Lean 4 proofs and `verifyReport`

- **Inspecting coverage:** Run `ms build file.ms --emit lean -o Verify.lean`. The emitted file includes `verifyReport`, which classifies every function in the module as `Proven` (fully verified), `Assumed` (verified under Manuscript runtime contracts), or `Unverified` (with the exact reason, such as a general non-counted loop or unmodeled FFI call).
- **Verified runtime core (`Manuscript.RuntimeProofs`):** Ships machine-checked, zero-`sorry` Lean 4 proofs of core C and standard-library runtime algorithms (64-bit wrapping arithmetic and bit rotations, open-addressing hash-table live-bit and linear-probing termination, checked arithmetic soundness, ring-buffer invariants, and UTF-8 lead-byte decoding progress).
- **Interactive Lean proofs:** For general `while` loops or custom domain theorems, edit the emitted `Verify.lean` and prove theorems directly against `Manuscript.Exec` and `Manuscript.Loop.runLoop_ind` / `runLoopBreak_ind`.

For a complete stateful service example, see the [Formal verification cookbook recipe](../cookbook/formal-verification.md).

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

import panic from "@std/core.ms"

/*
Static verification helpers for `verify "name" { ... }` blocks and function preconditions.

Use `given[T]()` inside a `verify` block to introduce a fresh symbolic value of type `T`,
`require(condition)` to constrain symbolic inputs or declare a caller-checked precondition at the top
of a function, and `prove(condition)` to state a property that must hold on every reachable path.
Pair with `fn T.invariant() Bool` and `fn T.transition(next T) Bool` for state-machine laws, and
check proofs with `ms check --only verify <file.ms>` (or export Lean 4 with `ms build --emit lean`).

Example:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, prove, require from "@std/test/verify.ms"

fn clamp_nonneg(n Int) Int {
	if n < 0 {
		return 0
	}
	return n
}

verify "clamp_nonneg is never negative" {
	n := given[Int]()
	require(n > -1000000 and n < 1000000)
	prove(clamp_nonneg(n) >= 0)
}

fn main() Void {
	return
}
```
*/

// Introduces a fresh symbolic owned value of static type `T`. Valid only inside a
// `verify` block.
export fn given[T]() T {
	panic("given() is only valid inside a verify block")
}

// Assumes `condition` holds from this point onward. Inside a `verify` block, filters
// symbolic inputs from `given[T]()`; at the top of a function, declares a precondition
// that verified callers prove statically and unverified callers check at runtime.
export fn require(condition Bool) Void {
	if not condition {
		panic("require() precondition failed")
	}
}

// Asserts that `condition` holds on every reachable execution path. Inside a `verify`
// block, proved statically in Lean 4.
export fn prove(condition Bool) Void {
	if not condition {
		panic("prove() assertion failed")
	}
}

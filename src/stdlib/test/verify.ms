import panic from "@std/core.ms"

/*
Static verification helpers for `verify "name" { ... }` blocks and function preconditions.

Use `given[T]()` inside a `verify` block to introduce a fresh symbolic value of type `T`,
`require(condition)` to constrain symbolic inputs or declare a caller-checked precondition at the top
of a function, and `prove(condition)` to state a property that must hold on every reachable path.

Example:

<!-- manuscript-example: {"mode":"check"} -->
```manuscript
import given, require, prove from "@std/test/verify.ms"

verify "non-negative square" {
	n := given[Int]()
	require(n > -1000000 and n < 1000000)
	prove(n * n >= 0)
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

// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
)

fn check(value Int) Void! {
	if value < 0 { return error(Error("negative", kind: "EINVAL")) }

	return ok()
}

fn run(step fn(Int) Void!, value Int) Void! {
	return step(value)
}

test "a closure that ends after ? returns ok like a named function" {
	var calls = 0
	step := fn(value Int) Void! => {
		check(value)?
		calls += 1
	}

	expect_ok(run(step, 1))?
	expect_ok(run(step, 2))?
	expect_equal(calls, 2)?
}

test "a closure that ends after ? passes the failure on" {
	step := fn(value Int) Void! => {
		check(value)?
	}

	failure := expect_error(run(step, -1))?
	expect_equal(failure.kind, "EINVAL")?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0

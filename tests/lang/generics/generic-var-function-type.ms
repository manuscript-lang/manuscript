// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn identity[T](hold value &T) &T {
	return value
}

fn increment(var value &Int) Void {
	value += 1
}

fn peek(value Int) Int {
	return value
}

test "an explicit generic argument can be a function type with a var parameter" {
	change := identity[fn(var &Int) Void](increment)
	var value = 1
	change(value)
	expect_equal(value, 2)?
}

test "a var function type nests inside another generic argument" {
	boxed List[fn(var &Int) Void] := identity[List[fn(var &Int) Void]]([increment])
	var value = 1
	boxed[0](value)
	expect_equal(value, 2)?
}

test "plain function types and indexed values still parse as before" {
	same := identity[fn(Int) Int](peek)
	table := [1, 2, 3]
	expect_equal(same(table[1]), 2)?

	var inferred = 5
	identity(increment)(inferred)
	expect_equal(inferred, 6)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0

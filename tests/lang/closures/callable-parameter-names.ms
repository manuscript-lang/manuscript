// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn first(amount Int) Int => amount + 1

fn second(value Int) Int => value + 2

fn choose[T](hold left &T, right &T) &T => left

type Pair[T] {
	left T
	right T
}

test "callable identity uses ordered types rather than parameter names" {
	selected := choose(first, second)
	expect_equal(selected(3), 4)?
	expect_equal(choose(second, first)(3), 5)?

	callbacks := [first, second]
	expect_equal(callbacks[0](3), 4)?
	expect_equal(callbacks[1](3), 5)?

	pair := Pair(first, second)
	expect_equal(pair.left(3), 4)?
	expect_equal(pair.right(3), 5)?

	var callback = first
	callback = second
	expect_equal(callback(3), 5)?

	factory := fn(flag Bool) {
		if flag { return first }
		return second
	}

	expect_equal(factory(true)(3), 4)?
	expect_equal(factory(false)(3), 5)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

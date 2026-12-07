// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn ascending(xs List[Int]) List[Int] {
	return xs.sorted(compare: fn(left, right Int) Int => return left - right)
}

fn descending(xs List[Int]) List[Int] {
	return xs.sorted(compare: fn(left, right Int) Int => return right - left)
}

test "a difference comparator sorts by value" {
	expect_equal(ascending([5, -3, 9, 0, -3, 7]), [-3, -3, 0, 5, 7, 9])?
	expect_equal(descending([5, -3, 9, 0, -3, 7]), [9, 7, 5, 0, -3, -3])?
	expect_equal(ascending([]), List[Int]())?
	expect_equal(ascending([4]), [4])?
}

test "a difference comparator still faults when a subtraction overflows" {
	wide := [9223372036854775807, -9223372036854775807, 0]
	(expect_contains(expect_fault(() => _ignored := ascending(wide))?, "Int overflow")?)

	near := [9223372036854775807, 1, 0]
	expect_equal(ascending(near), [0, 1, 9223372036854775807])?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0

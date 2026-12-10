// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn bump(var xs &List[Int], i Int) Bool {
	if var n = xs[i]? {
		n += 1
		return true
	}

	return false
}

test "list probe" {
	var xs = [1, 2]
	expect_equal(bump(xs, 1), true)?
	expect_equal(bump(xs, 2), false)?
	expect_equal(bump(xs, -1), false)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

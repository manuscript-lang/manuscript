// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

test "a closure that only assigns a captured variable changes it" {
	var xs = ["a", "b"]
	var n = 0

	reset := () => {
		xs = ["c"]
		n = 7
	}

	reset()
	expect_equal(xs, ["c"])?
	expect_equal(n, 7)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

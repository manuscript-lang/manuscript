// conform: tags=optional,ownership,testing,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn pick(first, second, third &String?) String {
	return (first or second or third or "fallback").clone()
}

test "chained nullable or borrows in place without copying" {
	a String? := null
	b String? := null
	c String? := "found"
	expect_equal(a or b or c or "fallback", "found")?
	expect_equal(c, "found")?

	d String? := "first"
	e String? := "second"
	expect_equal(d or e or "fallback", "first")?
	expect_equal(d, "first")?
	expect_equal(e, "second")?

	expect_equal(pick(null, null, "third"), "third")?
	expect_equal(pick(null, "second", "third"), "second")?
	expect_equal(pick(null, null, null), "fallback")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

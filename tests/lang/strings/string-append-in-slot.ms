// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	expect_equal, expect_true from "@std/test/test.ms",
	monotonic from "@std/time.ms",
)

// A string built with `+=` of an f-string while a call that can fault is live stays
// linear: the variable lives in a slot, and the append still grows it in place instead
// of copying it each time.
fn build(n Int) String {
	var b = ""
	for i in 0..n {
		b += f"line {i} and more text\n"
	}
	return b
}

test "appending an f-string 200000 times grows the string in place" {
	started := monotonic()
	s := build(200000)
	elapsed_ns := monotonic().difference(started).nanos
	expect_equal(s.length(), 5088890)?
	expect_equal(s.starts_with("line 0 and more text\nline 1 "), true)?

	// Linear growth takes tens of milliseconds; quadratic growth takes tens of seconds.
	expect_true(elapsed_ns < 10000000000)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

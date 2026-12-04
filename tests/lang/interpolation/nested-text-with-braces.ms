// conform: tags=interpolation
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A text literal inside an interpolation hides its braces from the interpolation's end.
test "braces in a nested text literal" {
	m := {"}": 1, "{": 2}
	expect_equal(f"{m["}"]}", "1")?
	expect_equal(f"{m["{"]}-{"}"}", "2-}")?
	expect_equal(f"{f"{"{"}"}", "{")?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

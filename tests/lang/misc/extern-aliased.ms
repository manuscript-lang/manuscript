// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	expect_equal from "@std/test/test.ms",

	abs as abs_i64 from "./support/c_abs_i64.ms",
)

extern fn abs(value Int32) Int32

test "aliased extern declarations with differing signatures compile and run" {
	expect_equal(abs(-42), 42)?
	expect_equal(abs_i64(-19), 19)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

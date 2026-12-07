// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	expect_equal from "@std/test/test.ms",
	is_digit, is_mark, is_punctuation, is_symbol from "@std/unicode.ms",
)

test "general category predicates" {
	expect_equal(is_digit(53), true)?
	expect_equal(is_digit(1635), false)?
	expect_equal(is_punctuation(33), true)?
	expect_equal(is_punctuation(8230), true)?
	expect_equal(is_punctuation(97), false)?
	expect_equal(is_symbol(36), true)?
	expect_equal(is_symbol(97), false)?
	expect_equal(is_mark(769), true)?
	expect_equal(is_mark(97), false)?
	expect_equal(is_punctuation(-1), false)?
	expect_equal(is_symbol(55296), false)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0

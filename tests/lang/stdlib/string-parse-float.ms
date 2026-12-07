// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	infinity, parse_float from "@std/math/math.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

test "parse_float reads integers decimals and exponents" {
	expect_equal("42".parse_float(), 42.0)?
	expect_equal("-0.5".parse_float(), -0.5)?
	expect_equal("+3.25".parse_float(), 3.25)?
	expect_equal("-1.25e2".parse_float(), -125.0)?
	expect_equal("5E-1".parse_float(), 0.5)?
}

test "parse_float accepts the special spellings of math.parse_float" {
	expect_equal("Infinity".parse_float(), infinity)?
	expect_equal("-Infinity".parse_float(), -infinity)?
	expect_equal("+Infinity".parse_float(), infinity)?
	expect_true(("NaN".parse_float() or panic("called get() on null")).is_nan())?
}

test "parse_float returns none for invalid or out-of-range text" {
	for text in [
		"", " 1.0", "1.0 ", "1_0", "1.", ".5", "0x1p2", "nan", "inf", "abc", "1e999",
		"+NaN"
	] {
		expect_equal(text.parse_float(), null)?
	}
}

test "parse_float agrees with math.parse_float" {
	for text in ["7", "-2.5e3", "1.", "oops", "1e999"] {
		expect_equal(text.parse_float(), parse_float(text).to_optional())?
	}
}
// expect-exit: 0
// expect-tests: passed=4 failed=0

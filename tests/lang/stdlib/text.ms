// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
	expect_equal, expect_error, expect_ok from "@std/test/test.ms",
	quote, quote_ascii, unquote from "@std/text.ms",
)

test "text conversions and quoting" {
	expect_equal("YES".parse_bool(), true)?
	expect_equal("x".parse_bool(), null)?
	expect_equal(quote("a\"b\n"), "\"a\\\"b\\n\"")?
	expect_equal(quote_ascii("é🙂"), "\"\\u{e9}\\u{1f642}\"")?
	(expect_equal(expect_ok(unquote("\"a\\tb\\u{e9}\""))?, "a\tbé")?)
	(
		expect_equal(
			expect_error(unquote("abc"))?,
			Error("string: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_equal(
			expect_error(unquote("\"a\"b\""))?,
			Error("string: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_equal(
			expect_error(unquote("\"\\q\""))?,
			Error("string: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_equal(
			expect_error(unquote("\"\\u{d800}\""))?,
			Error("string: invalid input", kind: "EINVAL"),
		)?
	)
	(
		expect_equal(
			expect_ok(unquote(quote("tab\there \"q\" \\ é🙂\u{1}")))?,
			"tab\there \"q\" \\ é🙂\u{1}",
		)?
	)
}

test "parse_int radix 0 reads a prefix and others reject it" {
	text := "-0x1f"
	expect_equal(parse_int(text, 0)?, -31)?
	expect_equal(parse_int("0b101", 0)?, 5)?
	expect_equal(parse_int("-ff", 16)?, -255)?
	expect_equal(parse_int("+ff", 16)?, 255)?
	expect_equal(parse_int("-9223372036854775808", 10)?, -9223372036854775807 - 1)?
	expect_equal(parse_int(text, 16).is_error(), true)?
	expect_equal(parse_int(text, 10).is_error(), true)?
	expect_equal(parse_int("-", 10).is_error(), true)?
	expect_equal(parse_int("0x", 0).is_error(), true)?
	expect_equal(parse_int("9223372036854775808", 10).is_error(), true)?
	expect_equal(parse_int("12", 2).is_error(), true)?
}

test "text quoting keeps braces plain and escapes literal controls" {
	expect_equal(quote("{x}"), "\"{x}\"")?
	(expect_equal(expect_ok(unquote("\"{x}\""))?, "{x}")?)
	(expect_equal(expect_ok(unquote("\"\\{x\\}\""))?, "{x}")?)
	expect_equal(quote("}"), "\"}\"")?
	expect_equal(quote("\\u{41}"), "\"\\\\u{41}\"")?
	(expect_equal(expect_ok(unquote("\"\\\\u{41}\""))?, "\\u{41}")?)

	for scalar in [0, 31, 127, 128, 133, 159, 8232, 8233, 8234, 8238, 8294, 8297] {
		text := from_scalars([scalar])?
		expected := "\"\\u{" + scalar.to_hex() + "}\""
		expect_equal(quote(text), expected)?
		(expect_equal(expect_ok(unquote(quote(text)))?, text)?)
	}
}

test "text Unicode escapes reject signs nonhex digits and excess width" {
	for text in [
		"\"\\u{}\"", "\"\\u{+41}\"", "\"\\u{-0}\"", "\"\\u{ 41}\"", "\"\\u{41 }\"",
		"\"\\u{0x41}\"", "\"\\u{0000000}\"", "\"\\u{00000041}\"", "\"\\u{g}\"",
		"\"\\u{d800}\"", "\"\\u{110000}\"", "\"\\u{ffffffffffffffff}\""
	] {
		(
			expect_equal(
				expect_error(unquote(text))?,
				Error("string: invalid input", kind: "EINVAL"),
			)?
		)
	}
}

test "text Unicode escapes preserve scalar boundaries and leading zeros" {
	(expect_equal(expect_ok(unquote("\"\\u{000000}\""))?, from_scalars([0])?)?)
	(expect_equal(expect_ok(unquote("\"\\u{000041}\""))?, from_scalars([65])?)?)
	(expect_equal(expect_ok(unquote("\"\\u{d7ff}\""))?, from_scalars([55295])?)?)
	(expect_equal(expect_ok(unquote("\"\\u{E000}\""))?, from_scalars([57344])?)?)
	(expect_equal(expect_ok(unquote("\"\\u{10FFFF}\""))?, from_scalars([1114111])?)?)
}

test "text quoting round trips scalar and escape neighbors" {
	for scalar in [
		0, 9, 10, 13, 31, 32, 34, 92, 123, 125, 127, 128, 159, 233, 2047, 2048, 8234,
		8297, 55295, 57344, 65535, 65536, 1114111
	] {
		text := "prefix " + (from_scalars([scalar])?) + " suffix"
		(expect_equal(expect_ok(unquote(quote(text)))?, text)?)

		ascii := quote_ascii(text)
		for value in ascii.scalar_values() {
			expect_equal(value < 128, true)?
		}
		(expect_equal(expect_ok(unquote(ascii))?, text)?)
	}
}
// expect-exit: 0
// expect-tests: passed=6 failed=0

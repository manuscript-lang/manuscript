// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
	is_alphabetic,
	is_alphanumeric,
	is_ascii,
	is_control,
	is_lowercase,
	is_numeric,
	is_uppercase,
	is_whitespace from "@std/unicode.ms",
)

test "Unicode properties distinguish letters numbers marks and symbols" {
	for text in ["A", "é", "中", "\u{345}"] {
		expect_true(is_alphabetic(text.scalar_at(0)))?
		expect_true(is_alphanumeric(text.scalar_at(0)))?
	}

	for text in ["7", "٣", "Ⅷ", "½"] {
		expect_true(is_numeric(text.scalar_at(0)))?
		expect_true(is_alphanumeric(text.scalar_at(0)))?
	}

	expect_false(is_numeric("中".scalar_at(0)))?
	expect_false(is_alphabetic("\u{301}".scalar_at(0)))?
	expect_false(is_alphanumeric("🙂".scalar_at(0)))?
	expect_true(is_lowercase("é".scalar_at(0)))?
	expect_true(is_uppercase("É".scalar_at(0)))?
	expect_true(is_uppercase("Ⅷ".scalar_at(0)))?
	expect_true(is_lowercase("ⅷ".scalar_at(0)))?
}

test "Unicode whitespace and controls keep distinct property sets" {
	for value in [9, 10, 11, 12, 13, 32, 133, 160, 5760, 8232, 8233, 8239, 8287, 12288] {
		expect_true(is_whitespace(value))?
	}
	for value in 8192..8203 { expect_true(is_whitespace(value))? }
	for value in [0, 8203, 8205, 65279] { expect_false(is_whitespace(value))? }
	for value in [0, 9, 31, 127, 133, 159] { expect_true(is_control(value))? }
	for value in [32, 160, 8205, 65279] { expect_false(is_control(value))? }
	for value in 0..128 { expect_true(is_ascii(value))? }
	expect_false(is_ascii(128))?
}

test "Unicode invalid scalars never wrap into valid characters" {
	predicates := [
		is_alphabetic, is_alphanumeric, is_numeric, is_lowercase, is_uppercase,
		is_whitespace, is_control, is_ascii
	]
	for value in [-9223372036854775808, -1, 55296, 57343, 1114112, 9223372036854775807] {
		for predicate in predicates { expect_false(predicate(value))? }
	}
	for predicate in predicates {
		expect_false(predicate(1114111))?
	}
}

test "Unicode predicates can be passed as ordinary function values" {
	values := [65, 233, 32, 51, 128578]
	expect_equal(values.filter(is_alphanumeric), [65, 233, 51])?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0

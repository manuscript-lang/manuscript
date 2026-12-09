// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

test "padding returns a plain String" {
	expect_equal("7".pad_start(3, "0"), "007")?
	expect_equal("id".pad_end(5, "."), "id...")?
	expect_equal("7".pad_start(3), "  7")?
	expect_equal("id".pad_end(5), "id   ")?
	expect_equal("x".pad_start(4, "ab"), "abax")?
	expect_equal("x".pad_end(4, "ab"), "xaba")?
}

test "padding counts scalars" {
	expect_equal("é".pad_start(3, "🙂"), "🙂🙂é")?
	expect_equal("x".pad_end(4, "é🙂"), "xé🙂é")?
}

test "repeated fills keep pattern and scalar boundaries" {
	expect_equal("ab".repeat(17), "ababababababababababababababababab")?
	expect_equal("é🙂".repeat(5), "é🙂é🙂é🙂é🙂é🙂")?
	expect_equal("!".pad_start(10, "ab"), "ababababa!")?
	expect_equal("!".pad_end(6, "é🙂"), "!é🙂é🙂é")?
}

test "a padded result past the inline size keeps its text and length" {
	long_start := "name".pad_start(40, "-=")
	expect_equal(long_start, "-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=-=name")?
	expect_equal(long_start.length(), 40)?

	long_end := "name".pad_end(30, " ")
	expect_equal(long_end, "name" + " ".repeat(26))?
	expect_equal(long_end.length(), 30)?

	wide := "é".pad_start(30, "🙂")
	expect_equal(wide, "🙂".repeat(29) + "é")?
	expect_equal(wide.scalar_length(), 30)?
	expect_equal(wide.view(wide.length() - 2, wide.length()), "é")?
}

test "a short target, negative target or empty padding leaves the text unchanged" {
	min_i := -9223372036854775807 - 1
	expect_equal("abc".pad_start(2, "-"), "abc")?
	expect_equal("abc".pad_end(3, "-"), "abc")?
	expect_equal("x".pad_start(min_i.to_uint64() or 0, " "), "x")?
	expect_equal("x".pad_end(min_i.to_uint64() or 0, " "), "x")?
	expect_equal("x".pad_end(4, ""), "x")?
	expect_equal("".pad_start(2, ""), "")?
}

test "a table row needs no unwrap" {
	row := "total".pad_end(8, " ") + 42.to_string().pad_start(5, " ")
	expect_equal(row, "total      42")?
}

test "padding beyond the string limit faults" {
	message := expect_fault(
		() => {
			_huge := "ab".pad_start(9223372036854775807, "xyz")
		}
	)?
	expect_contains(message, "limit exceeded")?
}

test "fixed-digit float formatting returns a plain String" {
	expect_equal(3.14159.to_fixed(2), "3.14")?
	expect_equal(2.5.to_fixed(0), "2")?
	expect_equal(1234.5.to_precision(3), "1.23e+3")?
	expect_equal(0.00015.to_exponential(1), "1.5e-4")?
	expect_equal(1.005.to_fixed(2), "1.00")?
}

test "a digit count outside the range faults" {
	fixed := expect_fault(
		() => {
			_text := 1.0.to_fixed(101)
		}
	)?
	expect_contains(fixed, "to_fixed")?

	negative := expect_fault(
		() => {
			_text := 1.0.to_fixed(-1)
		}
	)?
	expect_contains(negative, "to_fixed")?

	precision := expect_fault(
		() => {
			_text := 1.0.to_precision(0)
		}
	)?
	expect_contains(precision, "to_precision")?

	exponential := expect_fault(
		() => {
			_text := 1.0.to_exponential(101)
		}
	)?
	expect_contains(exponential, "to_exponential")?
}

test "small strings join and repeat across the inline size" {
	n_end UInt := 17

	for n in 0..n_end {
		expect_equal("a".repeat(n).length(), n)?
		expect_equal(("x".repeat(n) + "yz").length(), n + 2)?
	}

	expect_equal("abcdefg" + "hijklmn", "abcdefghijklmn")?
	expect_equal("abcdefgh" + "ijklmno", "abcdefghijklmno")?
	expect_equal("abcdefgh" + "ijklmnop", "abcdefghijklmnop")?
	expect_equal("é".repeat(7) + "z", "éééééééz")?
	expect_equal("k".repeat(15), "kkkkkkkkkkkkkkk")?
	expect_equal("k".repeat(8) + "k".repeat(7), "k".repeat(15))?
	expect_equal("日本語".scalar_length(), 3)?
	expect_equal("日本語日本語".scalar_length(), 6)?
}
// expect-exit: 0
// expect-tests: passed=10 failed=0

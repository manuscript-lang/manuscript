// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

test "byte count preserves nonoverlap empty Unicode and NUL contracts" {
	texts := ["", "", "é🙂", "aaaaa", "ababa", "ééé", "a\u{0}a\u{0}"]
	parts := ["x", "", "", "aa", "aba", "éé", "\u{0}"]
	counts List[UInt] := [0, 1, 3, 2, 1, 1, 2]

	for i in 0..texts.length() {
		expect_equal(texts[i].count(parts[i]), counts[i])?

		bound := texts[i].count
		expect_equal(bound(parts[i]), counts[i])?
	}
}

test "prepared count handles long periodic ASCII and UTF8 needles" {
	widths List[UInt] := [1, 2, 3, 7, 16, 17, 31, 32, 33, 65]
	ascii := "a".repeat(256)
	unicode := "é🙂".repeat(256)

	for width in widths {
		expect_equal(ascii.count("a".repeat(width)), 256 / width)?
		expect_equal(unicode.count("é🙂".repeat(width)), 256 / width)?
	}

	expect_equal("abc".count("abcd"), 0)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0

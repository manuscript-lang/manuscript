// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_ok from "@std/test/test.ms"

test "fields omit empty items and preserve exact text" {
	expect_equal("".fields(), List[String]())?
	expect_equal(" \t\r\n".fields(), List[String]())?
	expect_equal("\t alpha  beta\r\n gamma \t".fields(), ["alpha", "beta", "gamma"])?
	expect_equal("é\u{a0}🙂\u{2003}e\u{301}".fields(), ["é", "🙂", "e\u{301}"])?
	expect_equal("a\u{0}b c".fields(), ["a\u{0}b", "c"])?
	expect_equal("a\u{200b}b c\u{feff}d".fields(), ["a\u{200b}b", "c\u{feff}d"])?
}

test "fields recognize the complete Unicode whitespace set" {
	spaces := [
		"\t", "\n", "\u{b}", "\u{c}", "\r", " ", "\u{85}", "\u{a0}", "\u{1680}",
		"\u{2000}", "\u{2001}", "\u{2002}", "\u{2003}", "\u{2004}", "\u{2005}",
		"\u{2006}", "\u{2007}", "\u{2008}", "\u{2009}", "\u{200a}", "\u{2028}",
		"\u{2029}", "\u{202f}", "\u{205f}", "\u{3000}"
	]
	for space in spaces {
		expect_equal(f"{space}a{space}{space}é{space}".fields(), ["a", "é"])?
	}
}

test "fields work as a bound method and return independent results" {
	text := " alpha é "
	fields := text.fields
	var first = fields()
	first.set(0, "changed")
	expect_equal(fields(), ["alpha", "é"])?
	expect_equal(text, " alpha é ")?
}

test "fields handle large inputs and separator-heavy text" {
	word := "é".repeat(65536)
	expect_equal("  ".concat(word).concat("\u{2003}🙂 ").fields(), [word, "🙂"])?

	separators := "\u{a0} \t".repeat(65536)
	expect_equal(separators.fields(), List[String]())?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0

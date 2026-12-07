// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

test "string text helpers" {
	expect_equal("  a b\t c ".fields(), ["a", "b", "c"])?
	expect_equal("hello wORLD".title(), "Hello World")?
	expect_equal("xxabcxx".trim_chars("x"), "abc")?
	expect_equal("a,b,c".split_after(","), ["a,", "b,", "c"])?
	expect_equal("Straße".equal_fold("STRASSE"), true)?
	expect_equal("ı".equal_fold("I"), true)?
	expect_equal("banana".count("an"), 2)?
	expect_equal("a<b>".replace_each({"<": "&lt;", ">": "&gt;"}), "a&lt;b&gt;")?
	expect_equal("".fields(), List[String]())?
	expect_equal("a\u{a0}b".fields(), ["a", "b"])?
	expect_equal("a1b22c".fields_by(c => c >= "0" and c <= "9"), ["a", "b", "c"])?
	expect_equal("1a22bc3".fields_by(c => c >= "0" and c <= "9"), ["a", "bc"])?
	expect_equal("123".fields_by(c => c >= "0" and c <= "9"), List[String]())?
	expect_equal("".fields_by(c => c == " "), List[String]())?
	expect_equal("é 1éé  x".fields_by(c => c == " "), ["é", "1éé", "x"])?
	expect_equal("aaa".count(""), 4)?
	expect_equal("aaaa".count("aa"), 2)?
	expect_equal("héllo".trim_start_chars("hé"), "llo")?
	expect_equal("abc".trim_end_chars("cb"), "a")?
	expect_equal("abc".contains_any("xyc"), true)?
	expect_equal("héllo".index_any("lo"), 3)?
	expect_equal("abc".index_any(""), null)?
	expect_equal("ab".split_after(""), ["a", "b"])?
	expect_equal("a,b,".split_after(","), ["a,", "b,"])?
	expect_equal("élan vital".capitalize(), "Élan vital")?
	expect_equal("it's a dog".title(), "It's A Dog")?
	expect_equal("a1b".map_chars(c => if c == "1" { "" } else { c.upper() }), "AB")?
	expect_equal("héllo".find_char(c => c == "l"), 3)?
	expect_equal("aaa".replace_each({"aa": "b", "a": "c"}), "bc")?
	expect_equal("x".replace_each(Map[String, String]()), "x")?
}

test "replace_each without replacements preserves exact text" {
	pairs := Map[String, String]()

	for text in ["", "a", "héllo 🦀", "a\u{0}b", "e\u{301}"] {
		expect_equal(text.replace_each(pairs), text)?
		expect_equal(text.replace_each({"": "ignored"}), text)?
	}

	var source = "héllo 🦀"
	copied := source.replace_each(pairs)
	source = "changed"
	expect_equal(copied, "héllo 🦀")?
	expect_equal(source, "changed")?
	expect_equal(pairs.is_empty(), true)?
	expect_equal("".replace_each({"a": "b"}), "")?
	expect_equal("🦀é🦀".replace_each({"🦀": "x", "é": "y"}), "xyx")?
	expect_equal("ab".replace_each({"a": "ab"}), "abb")?
}

test "replace_each scans bytes with map order, multibyte keys and unmatched runs" {
	expect_equal(
		"a&b<c>\"d'e".replace_each(
			{
				"&": "&amp;",
				"<": "&lt;",
				">": "&gt;",
				"\"": "&quot;",
				"'": "&#39;"
			}
		),
		"a&amp;b&lt;c&gt;&quot;d&#39;e",
	)?
	expect_equal("abcabc".replace_each({"abd": "x", "ab": "y", "c": "z"}), "yzyz")?
	expect_equal("ab".replace_each({"a": "1", "ab": "2"}), "1b")?
	expect_equal("ab".replace_each({"ab": "2", "a": "1"}), "2")?
	expect_equal("aé🦀é".replace_each({"é": "e", "🦀": "crab", "": "x"}), "aecrabe")?
	expect_equal("ééa".replace_each({"éa": "!"}), "é!")?
	expect_equal("aaa".replace_each({"aaaa": "x"}), "aaa")?
	expect_equal("tail a".replace_each({"a": "b"}), "tbil b")?
}

// The reference walks every scalar, so it shares nothing with the windowed scans.
fn reference_start(text, set String) Int {
	var count = 0

	for c in text.chars() {
		if not set.contains(c) { return count }

		count += c.length()
	}

	return count
}

fn reference_end(text, set String) Int {
	cs := text.chars()
	var n = text.length()
	var i = cs.length()

	while i > 0 and set.contains(cs[i - 1]) {
		n -= cs[i - 1].length()
		i -= 1
	}

	return n
}

test "char-set trims and find_char agree with a scalar walk across scan windows" {
	for lead in [0, 1, 31, 32, 33, 95, 96, 97, 300] {
		for trail in [0, 1, 31, 32, 33, 95, 96, 97, 300] {
			for core in ["", "é", "x", "xé😀y"] {
				text := ("é".repeat(lead) + core + "é".repeat(trail))
				expected_start := reference_start(text, "é")
				expected_end := reference_end(text, "é")
				expect_equal(
					text.trim_start_chars("é"),
					text.view(expected_start, text.length()),
				)?
				expect_equal(text.trim_end_chars("é"), text.view(0, expected_end))?
				expect_equal(
					text.find_char(c => c != "é"),
					if expected_start == text.length() { null } else { expected_start },
				)?

				if expected_start < expected_end {
					expect_equal(
						text.trim_chars("é"),
						text.view(expected_start, expected_end),
					)?
				} else {
					expect_equal(text.trim_chars("é"), "")?
				}
			}
		}
	}
}

test "slice and view agree on ASCII and non-ASCII text at scalar boundaries" {
	for text in ["", "abc", "é", "aé😀b"] {
		n := text.length()

		for count in [0, 1, 3, 6, 7, 100] {
			if count <= n and (count == n or text.scalar_at(count, -1) != -1) {
				expect_equal(text.view(0, count), text.slice(0, count))?
				expect_equal(text.view(count, n), text.slice(count, n))?
			} else if count > n {
				expect_equal(text.slice(0, count), text)?
			}
		}
	}
}

test "scalar_at gives the default outside the text and inside a scalar" {
	text := "aé😀b日"
	expect_equal(text.length(), 11)?
	expect_equal(text.scalar_at(0, -1), 97)?
	expect_equal(text.scalar_at(1, -1), 233)?
	expect_equal(text.scalar_at(3, -1), 128512)?
	expect_equal(text.scalar_at(8, -1), 26085)?
	for inside in [2, 4, 5, 6, 9, 10, 11, 12, -1] {
		expect_equal(text.scalar_at(inside, -1), -1)?
	}
	expect_equal(text.scalar_at(-9223372036854775807 - 1, -1), -1)?
}

test "slice bounds from the end agree with the same bounds from the start on non-ASCII text" {
	text := "aé😀b日"
	n := text.length()

	for start in [-13, -11, -8, -4, -1, 0, 3, 8, 11] {
		for end in [-13, -8, -4, -1, 0, 1, 4, 7, 11] {
			a := if start < 0 { n + start } else { start }
			b := if end < 0 { n + end } else { end }
			if a >= 0 and b >= a and b <= n {
				expect_equal(text.slice(start, end), text.slice(a, b))?
			}
		}
	}
}

test "character-set trims cover each end, non-ASCII sets, empty sets and whole-text trims" {
	expect_equal("éxé—a—é".trim_chars("é—x"), "a")?
	expect_equal("  éa  é".trim_start_chars(" é"), "a  é")?
	expect_equal("é  aé  ".trim_end_chars(" é"), "é  a")?
	expect_equal("abc".trim_chars(""), "abc")?
	expect_equal("aaaa".trim_chars("a"), "")?
	expect_equal("".trim_end_chars("a"), "")?
	expect_equal("a😀b😀".trim_end_chars("😀"), "a😀b")?
	(
		expect_equal(
			("x".repeat(100000) + "é" + "y".repeat(100000)).trim_chars(
				"xy"
			),
			"é",
		)?
	)
}
// expect-exit: 0
// expect-tests: passed=8 failed=0

// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	RegexSpan, compile from "@std/regex.ms",
	expect_equal,
	expect_error,
	expect_null,
	expect_ok,
	expect_value from "@std/test/test.ms",
)

fn pairs(spans List[RegexSpan]) List[List[Int]] {
	var out = List[List[Int]](reserve: spans.length())
	for span in spans { out.append([span.start, span.end]) }
	return out
}

fn slots(spans List[RegexSpan?]) List[List[Int]?] {
	var out = List[List[Int]?](reserve: spans.length())

	for span in spans {
		present := span

		if present != null {
			out.append([present.start, present.end])
		} else {
			out.append(null)
		}
	}

	return out
}

test "match spans use UTF8 byte offsets and existing empty adjacency" {
	unicode := expect_ok(compile("é|🙂"))?
	(expect_equal(pairs(expect_ok(unicode.find_all_spans("aé🙂"))?), [[1, 3], [3, 7]])?)

	empty := expect_ok(compile(""))?
	(
		expect_equal(
			pairs(expect_ok(empty.find_all_spans("é🙂"))?),
			[[0, 0], [2, 2], [6, 6]],
		)?
	)

	adjacent := expect_ok(compile("a*"))?
	(
		expect_equal(
			pairs(expect_ok(adjacent.find_all_spans("a🙂🙂a"))?),
			[[0, 1], [5, 5], [9, 10]],
		)?
	)

	no_match := expect_ok(compile("x"))?
	(
		expect_equal(
			pairs(expect_ok(no_match.find_all_spans("é🙂", 0))?),
			List[List[Int]](),
		)?
	)
}

test "capture spans distinguish no match absent groups and empty captures" {
	re := expect_ok(compile("(a)?()"))?
	first := (expect_value(expect_ok(re.capture_spans(""))?)?)
	expected List[List[Int]?] := [[0, 0], null, [0, 0]]
	expect_equal(slots(first), expected)?

	absent := expect_ok(compile("(x)"))?
	(expect_null(expect_ok(absent.capture_spans("abc", 0))?)?)
	expect_equal(re.capture(""), ["", "", ""])?

	plain := expect_ok(compile("é"))?
	plain_expected List[List[Int]?] := [[1, 3]]
	(
		expect_equal(
			slots(expect_value(expect_ok(plain.capture_spans("aé", 1))?)?),
			plain_expected,
		)?
	)
	(
		expect_equal(
			expect_error(plain.capture_spans("aé", 0))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
}

test "capture rows clear absent groups and retain all group indices" {
	re := expect_ok(compile("(?P<left>é)|(🙂)"))?
	rows := expect_ok(re.capture_all_spans("é🙂é", 3, 9))?
	expect_equal(rows.length(), 3)?

	left List[List[Int]?] := [[0, 2], [0, 2], null]
	right List[List[Int]?] := [[2, 6], null, [2, 6]]
	expect_equal(slots(rows[0]), left)?
	expect_equal(slots(rows[1]), right)?

	last List[List[Int]?] := [[6, 8], [6, 8], null]
	expect_equal(slots(rows[2]), last)?

	bytes := "é🙂é".to_bytes()
	present := expect_value(rows[1][2].clone())?
	(
		expect_equal(
			expect_value(
				bytes.decode_utf8_range(present.start, present.end)
			)?,
			"🙂",
		)?
	)
}

test "span budgets cover whole and unmatched capture slots" {
	re := expect_ok(compile("(a)|(b)"))?
	(expect_equal(pairs(expect_ok(re.find_all_spans("ab", 2))?), [[0, 1], [1, 2]])?)
	(
		expect_equal(
			expect_error(re.find_all_spans("ab", 1))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			slots(expect_value(expect_ok(re.capture_spans("ab", 3))?)?),
			[[0, 1], [0, 1], null],
		)?
	)
	(
		expect_equal(
			expect_error(re.capture_spans("ab", 2))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)

	exact := expect_ok(re.capture_all_spans("ab", 2, 6))?
	expect_equal(exact.length(), 2)?
	(
		expect_equal(
			expect_error(re.capture_all_spans("ab", 2, 5))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			expect_error(re.capture_all_spans("ab", 1, 6))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			expect_ok(re.capture_all_spans("", 0, 0))?,
			List[List[RegexSpan?]](),
		)?
	)

	for cap in [-1, -9223372036854775808] {
		(
			expect_equal(
				expect_error(re.find_all_spans("", cap))?,
				Error(
					"regular expression: invalid input",
					kind: "EINVAL",
				),
			)?
		)
		(
			expect_equal(
				expect_error(re.capture_spans("", cap))?,
				Error(
					"regular expression: invalid input",
					kind: "EINVAL",
				),
			)?
		)
		(
			expect_equal(
				expect_error(re.capture_all_spans("", cap, null))?,
				Error(
					"regular expression: invalid input",
					kind: "EINVAL",
				),
			)?
		)
		(
			expect_equal(
				expect_error(re.capture_all_spans("", null, cap))?,
				Error(
					"regular expression: invalid input",
					kind: "EINVAL",
				),
			)?
		)
	}
}

test "span methods support bound calls and preserve anchor context" {
	re := expect_ok(compile("(?m)(^a)|(b$)"))?
	find := re.find_all_spans
	(
		expect_equal(
			pairs(expect_ok(find("za b\na b", null))?),
			[[3, 4], [5, 6], [7, 8]],
		)?
	)

	captures := re.capture_spans
	(
		expect_equal(
			slots(expect_value(expect_ok(captures("za b\na b", null))?)?),
			[[3, 4], null, [3, 4]],
		)?
	)

	all := re.capture_all_spans
	rows := expect_ok(all("za b\na b", null, null))?
	expect_equal(rows.length(), 3)?
}

test "span results remain bounded for dense matches" {
	text := "é🙂".repeat(32768)
	re := expect_ok(compile("(é)|(🙂)"))?
	(
		expect_equal(
			expect_error(re.find_all_spans(text, 1))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			expect_error(re.capture_all_spans(text, null, 3))?,
			Error("regular expression: limit exceeded", kind: "EOVERFLOW"),
		)?
	)
	(
		expect_equal(
			slots(expect_value(expect_ok(re.capture_spans(text, 3))?)?),
			[[0, 2], [0, 2], null],
		)?
	)
}
// expect-exit: 0
// expect-tests: passed=6 failed=0

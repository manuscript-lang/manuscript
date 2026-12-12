// Lexical lint rules: trailing whitespace (MSL001), a missing final newline (MSL002)
// and a `//` that reads like floor division (MSL133) (src/tooling/lint_text.c).
import (
	Bytes from "@std/bytes.ms",

	LintFinding, lint_finding from "./lint_finding.ms",
	lex from "@syntax/lexer.ms",
	TK_FSTRING, TK_RSTRING, TK_STRING, TokenList from "@syntax/token.ms",
)

fn is_digit(b UInt8) Bool => b >= 48 and b <= 57

fn is_alpha(b UInt8) Bool => (b >= 97 and b <= 122) or (b >= 65 and b <= 90)

fn is_alnum(b UInt8) Bool => is_digit(b) or is_alpha(b)

fn is_blank(b UInt8) Bool => b == 32 or b == 9

// The end of `bs[from, end)` with trailing spaces and tabs cut.
fn trim_end(bs &Bytes, from, end Int) Int {
	var e = end
	while e > from and is_blank(bs[e - 1]) {
		e -= 1
	}
	return e
}

// Whether byte `at` is outside any text literal, by the lexer.
fn outside_text(tokens &TokenList, at Int) Bool {
	var low = 0
	var high = tokens.kinds.length()

	while low < high.to_int_wrapping() {
		middle := low + (high.to_int_wrapping() - low) / 2

		if tokens.ends[middle].to_int() <= at {
			low = middle + 1
		} else {
			high = middle.to_uint64_wrapping()
		}
	}

	if low == tokens.kinds.length().to_int_wrapping() { return true }

	kind := tokens.kinds[low]
	is_text := kind == TK_STRING or kind == TK_FSTRING or kind == TK_RSTRING
	return not (is_text and tokens.starts[low].to_int() <= at)
}

// Whether the `//` at byte `slash` of the line `bs[from, end)` ends an expression and
// holds only a number:
// `mid := (lo + hi) // 2`, a Python floor division that compiles as `(lo + hi)`.
fn floor_division_shape(bs &Bytes, from, end, slash Int) Bool {
	before := trim_end(bs, from, slash)
	last UInt8 := if before > from { bs[before - 1] } else { 0 }
	operand_end := (
		before > from and (is_alnum(last) or last == 41 or last == 93 or last == 95)
	)

	// The comment: what follows `//`, trimmed, without trailing brackets.
	var start = slash + 2
	var stop = end
	while start < stop and (is_blank(bs[start]) or bs[start] == 13) {
		start += 1
	}
	while stop > start and (is_blank(bs[stop - 1]) or bs[stop - 1] == 13) {
		stop -= 1
	}
	while stop > start and (bs[stop - 1] == 41 or bs[stop - 1] == 93) {
		stop -= 1
	}

	// `total := 1 + 2 * 3 // 7` annotates a result: the expression is all literals.
	var expression = before
	while expression > from and bs[expression - 1] != 61 and bs[expression - 1] != 58 {
		expression -= 1
	}

	var names_a_value = false
	for i in expression..before {
		names_a_value = names_a_value or is_alpha(bs[i]) or bs[i] == 95
	}
	if not operand_end or not names_a_value or start >= stop or not is_digit(bs[start]) {
		return false
	}

	for i in start..stop {
		if not is_digit(bs[i]) and bs[i] != 46 { return false }
	}
	return true
}

// The offset of the first `//` in `bs[from, end)`, or -1.
fn find_slashes(bs &Bytes, from, end Int) Int {
	var i = from

	while i + 1 < end {
		if bs[i] == 47 and bs[i + 1] == 47 { return i }

		i += 1
	}

	return -1
}

export fn lint_text(source &String) List[LintFinding] {
	var findings = List[LintFinding]()
	bs := source.view_bytes()
	n := bs.length()
	tokens := lex(0, source).tokens
	var offset = 0

	while offset < n.to_int_wrapping() {
		var end = offset
		while end < n.to_int_wrapping() and bs[end] != 10 {
			end += 1
		}

		next := if end < n.to_int_wrapping() { end + 1 } else { end }
		var body_end = end
		if body_end > offset and bs[body_end - 1] == 13 { body_end -= 1 }

		trimmed := trim_end(bs, offset, body_end)
		if trimmed != body_end and outside_text(tokens, trimmed) {
			findings.append(lint_finding(
				"MSL001", trimmed.to_uint32() or 0, "Remove trailing whitespace"
			))
		}

		slash := find_slashes(bs, offset, body_end)
		if (
			slash >= 0 and floor_division_shape(bs, offset, body_end, slash)
			and outside_text(tokens, slash)
		) {
			findings.append(lint_finding(
				"MSL133",
				slash.to_uint32() or 0,
				"`//` starts a comment, so everything after it is ignored; Int `/` already truncates, so write `a / 2` for a floor division",
			))
		}
		offset = next
	}

	if n > 0 and bs[n - 1] != 10 {
		findings.append(
			lint_finding(
				"MSL002", n.to_uint32() or 0, "End the file with a newline"
			)
		)
	}
	return findings
}

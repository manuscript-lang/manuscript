import (
	Bytes from "@std/bytes.ms",

	first_escape_candidate from "@std/internal/text/scan.ms",
)

// Wraps text in double quotes and escapes it the way JSON does. A control character
// below U+0020 gets its short JSON escape where one exists, otherwise \uXXXX. U+007F is
// always escaped as \uXXXX. Pass `escape_c1: true` to escape U+0080 to U+009F too, and
// `html_safe: true` to escape `<`, `>`, `&`, U+2028 and U+2029 so the result can sit in an
// HTML script block or be read as JavaScript.
export fn quote_text(text &String, escape_c1, html_safe Bool = false) String {
	bytes := text.view_bytes()
	n := bytes.length()
	var result = ""
	result.reserve(n + 4)
	result += "\""

	var run UInt = 0
	var at UInt = 0

	while at < n {
		at = first_escape_candidate(bytes, n, at, html_safe or escape_c1)
		if at >= n { break }

		code := escape_code_at(bytes, at, escape_c1, html_safe)

		if code < 0 {
			at += 1
			continue
		}

		result += text.view(run, at)
		result += escaped(code)
		at += width_of(code)
		run = at
	}

	result += text.view(run, n)
	result += "\""
	return result
}

// The code point of the character that starts at byte `at` when it needs an escape, or
// -1 when it does not: a control character, a quote, a backslash or DEL; for
// `html_safe` also `<`, `>`, `&`, U+2028 and U+2029; for `escape_c1` U+0080 to U+009F.
fn escape_code_at(bytes &Bytes, at UInt, escape_c1, html_safe Bool) Int {
	b := bytes.get(at).to_int()
	if is_single_escape(b, html_safe) { return b }
	if b == 0xC2 and escape_c1 { return c1_control_at(bytes, at) }

	return if b == 0xE2 and html_safe { separator_at(bytes, at) } else { -1 }
}

// Whether the byte is a one-byte character that needs an escape: a control character, a
// quote, a backslash or DEL, and for `html_safe` also `<`, `>` and `&`.
fn is_single_escape(b Int, html_safe Bool) Bool {
	if b < 32 or b == 34 or b == 92 or b == 127 { return true }
	return html_safe and (b == 60 or b == 62 or b == 38)
}

// The code point of the C1 control (U+0080 to U+009F) whose lead byte is at `at`, or
// -1.
fn c1_control_at(bytes &Bytes, at UInt) Int {
	if at + 1 >= bytes.length() { return -1 }

	next := bytes.get(at + 1).to_int()
	return if next >= 0x80 and next <= 0x9F { next } else { -1 }
}

// The code point of the line or paragraph separator whose lead byte is at `at`, or -1.
fn separator_at(bytes &Bytes, at UInt) Int {
	if at + 2 >= bytes.length() or bytes.get(at + 1) != 0x80 { return -1 }

	last := bytes.get(at + 2).to_int()
	return if last == 0xA8 or last == 0xA9 { 0x2000 + last - 0x80 } else { -1 }
}

// The bytes of the character `escape_code_at` found: U+2028 and U+2029 take three and a
// C1 control two.
fn width_of(code Int) UInt {
	if code >= 0x2028 { return 3 }
	return if code >= 0x80 { 2 } else { 1 }
}

// The character with code point `code` as it is written inside the quotes.
fn escaped(code Int) String {
	if code == 34 { return "\\\"" }
	if code == 92 { return "\\\\" }
	if code == 10 { return "\\n" }
	if code == 9 { return "\\t" }
	if code == 13 { return "\\r" }
	if code == 8 { return "\\b" }
	if code == 12 { return "\\f" }

	return "\\u" + hex4(code)
}

// Four lowercase hex digits for a code unit, zero padded.
fn hex4(code Int) String {
	return code.to_hex().pad_start(4, "0")
}

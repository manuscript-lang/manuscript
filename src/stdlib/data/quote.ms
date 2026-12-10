import Bytes from "@std/bytes.ms"

// Wraps text in double quotes and escapes it the way JSON does. A control character
// below U+0020 gets its short JSON escape where one exists, otherwise \uXXXX. U+007F is
// always escaped as \uXXXX. Pass `escape_c1: true` to escape U+0080 to U+009F too, and
// `html_safe: true` to escape `<`, `>`, `&`, U+2028 and U+2029 so the result can sit in an
// HTML script block or be read as JavaScript.
export fn quote_text(text &String, escape_c1, html_safe Bool = false) String {
	bytes := text.view_bytes()
	n := bytes.length()
	if not any_needs_escape(bytes, escape_c1, html_safe) {
		return "\"".concat(text).concat("\"")
	}

	var result = ""
	result.reserve(n + 4)
	result += "\""
	for c in text.chars() { result += escaped(c, c.scalar_at(0), escape_c1, html_safe) }
	result += "\""
	return result
}

// Whether any byte may belong to a character that needs an escape; when none does, the
// text is quoted as it is.
fn any_needs_escape(bytes &Bytes, escape_c1, html_safe Bool) Bool {
	for i in 0..bytes.length() {
		if may_need_escape(bytes, i, escape_c1, html_safe) { return true }
	}
	return false
}

// Whether the byte at `i` may belong to a character that needs an escape: a control
// character, a quote, a backslash or DEL; for `html_safe` also `<`, `>`, `&` and the
// lead byte of U+2028 and U+2029; for `escape_c1` the lead byte of a C1 control.
fn may_need_escape(bytes &Bytes, i UInt, escape_c1, html_safe Bool) Bool {
	b := bytes.get(i).to_int()
	if b < 32 or b == 34 or b == 92 or b == 127 { return true }
	if html_safe and (is_html_unsafe(b) or b == 0xE2) { return true }

	return escape_c1 and starts_c1(bytes, i)
}

// Whether the bytes at `i` are the lead and a continuation of a C1 control (U+0080 to
// U+009F).
fn starts_c1(bytes &Bytes, i UInt) Bool {
	if bytes.get(i).to_int() != 0xC2 or i + 1 >= bytes.length() { return false }

	next := bytes.get(i + 1).to_int()
	return next >= 0x80 and next <= 0x9F
}

// The short JSON escape of a character that has one, or empty.
fn short_escape(c &String, code Int) String {
	if c == "\"" { return "\\\"" }
	if c == "\\" { return "\\\\" }
	if code == 10 { return "\\n" }
	if code == 9 { return "\\t" }
	if code == 13 { return "\\r" }
	if code == 8 { return "\\b" }
	if code == 12 { return "\\f" }

	return ""
}

// Whether the code point must be written as \uXXXX.
fn needs_unicode_escape(code Int, escape_c1, html_safe Bool) Bool {
	if code < 32 or code == 127 { return true }
	if escape_c1 and code >= 128 and code <= 159 { return true }

	return html_safe and is_html_unsafe(code)
}

// Whether the code point is one `html_safe` escapes: `<`, `>`, `&` and the line and
// paragraph separators.
fn is_html_unsafe(code Int) Bool {
	return code == 60 or code == 62 or code == 38 or code == 0x2028 or code == 0x2029
}

// The character `c` as it is written inside the quotes.
fn escaped(c &String, code Int, escape_c1, html_safe Bool) String {
	short := short_escape(c, code)
	if short != "" { return short }
	if needs_unicode_escape(code, escape_c1, html_safe) { return "\\u" + hex4(code) }

	return c.clone()
}

// Four lowercase hex digits for a code unit, zero padded.
fn hex4(code Int) String {
	return code.to_hex().pad_start(4, "0")
}

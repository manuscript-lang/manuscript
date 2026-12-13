import (
	Bytes from "@std/bytes.ms",

	first_escape_candidate, hex4 from "@std/internal/text/ascii.ms",
)

// Which characters beyond the always-escaped ones (a control character, a quote, a
// backslash) a JSON string escapes: DEL, U+0080 to U+009F, and the HTML-sensitive `<`,
// `>`, `&`, U+2028 and U+2029.
export type EscapeSet {
	del, c1, html Bool
}

// The offset of the first character at or after `start` that `set` escapes, or `n`.
export fn next_escape(bytes &Bytes, n, start UInt, set &EscapeSet) UInt {
	var at = start

	while at < n {
		at = first_escape_candidate(bytes, n, at, set.html or set.c1)
		if at >= n or escapes(bytes, at, set) { return at }

		at += 1
	}

	return n
}

// The bytes of the escaped character at `at`: U+2028 and U+2029 take three and a C1
// control two.
export fn escape_width(bytes &Bytes, at UInt) UInt {
	b := bytes.get(at).to_int()
	if b == 0xE2 { return 3 }

	return if b == 0xC2 { 2 } else { 1 }
}

// The escape written for the character at `at`, which `next_escape` found.
export fn escape_text(bytes &Bytes, at UInt) String {
	code := escape_code(bytes, at)

	return match code {
		34 => "\\\""
		92 => "\\\\"
		10 => "\\n"
		9 => "\\t"
		13 => "\\r"
		8 => "\\b"
		12 => "\\f"
		_ => "\\u" + hex4(code, false)
	}
}

// The code point of the escaped character at `at`.
fn escape_code(bytes &Bytes, at UInt) Int {
	b := bytes.get(at).to_int()
	if b == 0xC2 { return bytes.get(at + 1).to_int() }
	if b == 0xE2 { return 0x2000 + bytes.get(at + 2).to_int() - 0x80 }

	return b
}

// Whether `set` escapes the ASCII byte `b`.
fn ascii_escapes(b Int, set &EscapeSet) Bool {
	if b < 32 or b == 34 or b == 92 { return true }
	if b == 127 { return set.del }

	return set.html and (b == 60 or b == 62 or b == 38)
}

// Whether `set` escapes the character at `at`.
fn escapes(bytes &Bytes, at UInt, set &EscapeSet) Bool {
	b := bytes.get(at).to_int()
	if b < 128 { return ascii_escapes(b, set) }
	if b == 0xC2 { return set.c1 and c1_control_at(bytes, at) }

	return b == 0xE2 and set.html and separator_at(bytes, at)
}

// Whether the bytes at `at` are a C1 control, U+0080 to U+009F.
fn c1_control_at(bytes &Bytes, at UInt) Bool {
	if at + 1 >= bytes.length() { return false }

	next := bytes.get(at + 1).to_int()
	return next >= 0x80 and next <= 0x9F
}

// Whether the bytes at `at` are U+2028 or U+2029.
fn separator_at(bytes &Bytes, at UInt) Bool {
	if at + 2 >= bytes.length() or bytes.get(at + 1) != 0x80 { return false }

	last := bytes.get(at + 2).to_int()
	return last == 0xA8 or last == 0xA9
}

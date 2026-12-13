import (
	Bytes from "@std/bytes.ms",

	first_escape_candidate, hex4 from "@std/internal/text/ascii.ms",
)

// The offset of the first character at or after `start` that is escaped, or the length
// of `bytes`. Beyond a control character, a quote and a backslash, `del` escapes DEL,
// `c1` escapes U+0080 to U+009F, and `html` escapes `<`, `>`, `&`, U+2028 and U+2029.
export fn next_escape(bytes &Bytes, start UInt, del, c1, html Bool) UInt {
	n := bytes.length()
	wide := html or c1
	var at = start

	while at < n {
		at = first_escape_candidate(bytes, n, at, wide)
		if at >= n { return n }

		b := bytes[at]
		if b < b' ' or b == b'"' or b == b'\\' { return at }
		if escapes_other(bytes, at, del, c1, html) { return at }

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

// Whether the candidate at `at`, which is not a control character, a quote or a
// backslash, is escaped under `del`, `c1` and `html`.
fn escapes_other(bytes &Bytes, at UInt, del, c1, html Bool) Bool {
	b := bytes[at].to_int()
	if b == 127 { return del }
	if b == 0xC2 { return c1 and c1_control_at(bytes, at) }
	if b == 0xE2 { return html and separator_at(bytes, at) }

	return html and (b == 60 or b == 62 or b == 38)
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

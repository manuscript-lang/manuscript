import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	trailing_zeros from "@std/math/bits.ms",

	I64_MAX from "@std/internal/runtime/errors.ms",
)

// Whether `raw[i..]` starts U+2028 or U+2029, with `n` bytes in `raw`.
export fn is_line_separator(raw &Bytes, n, i UInt) Bool {
	if raw.get(i) != 0xE2 or i + 2 >= n { return false }
	if raw.get(i + 1) != 0x80 { return false }

	b2 := raw.get(i + 2).to_int()
	return b2 == 0xA8 or b2 == 0xA9
}

// The two-character escape of a control or quote byte, or "" when it has none.
export fn short_escape(c Int) String {
	return match c {
		34 => "\\\""
		92 => "\\\\"
		8 => "\\b"
		12 => "\\f"
		10 => "\\n"
		13 => "\\r"
		9 => "\\t"
		_ => ""
	}
}

// Zero-copy cursor over borrowed bytes shared by text parsers.
export type ByteCursor {
	raw &Bytes
	at UInt = 0
}

fn ByteCursor.done() Bool {
	return self.at >= self.raw.length()
}

fn ByteCursor.peek() UInt8? {
	if self.at >= self.raw.length() { return null }
	return self.raw.get(self.at)
}

fn ByteCursor.peek_at(offset UInt) UInt8? {
	pos := self.at + offset
	if pos >= self.raw.length() { return null }

	return self.raw.get(pos)
}

fn var ByteCursor.take() UInt8? {
	if self.at >= self.raw.length() { return null }

	b := self.raw.get(self.at)
	self.at += 1
	return b
}

fn var ByteCursor.eat(b UInt8) Bool {
	if self.at >= self.raw.length() or self.raw.get(self.at) != b { return false }

	self.at += 1
	return true
}

fn var ByteCursor.skip_blanks() Void {
	n := self.raw.length()

	while self.at < n {
		b := self.raw.get(self.at)
		if b != b' ' and b != b'\t' { break }

		self.at += 1
	}
}

fn var ByteCursor.skip_digits() Void {
	n := self.raw.length()

	while self.at < n {
		b := self.raw.get(self.at)
		if b < b'0' or b > b'9' { break }

		self.at += 1
	}
}

fn var ByteCursor.skip_until_byte(stop UInt8) UInt {
	start := self.at
	self.at = self.raw.index_of_byte(stop, self.at) or self.raw.length()
	return start
}

// ASCII byte classes, conversions over byte codes, and decimal digit runs, shared by
// the text parsers.

// The byte at `at` as an Int, or -1 past the end.
export fn byte_at(data &Bytes, at UInt) Int {
	if at >= data.length() { return -1 }
	return data.get(at).to_int()
}

// The escape character that starts every terminal control sequence.
export esc := "\u{1b}"

// Whether `c` is `0`-`9`.
export fn ascii_digit(c UInt8) Bool {
	return c >= b'0' and c <= b'9'
}

// Whether `c` is `A`-`Z` or `a`-`z`.
export fn ascii_letter(c UInt8) Bool {
	return (c >= b'A' and c <= b'Z') or (c >= b'a' and c <= b'z')
}

// Whether `c` is an ASCII digit or letter.
export fn ascii_alnum(c UInt8) Bool {
	return ascii_digit(c) or ascii_letter(c)
}

// Whether `c` is a space, tab, newline, vertical tab, form feed or carriage return.
export fn ascii_space(c UInt8) Bool {
	return c == b' ' or (c >= b'\t' and c <= b'\r')
}

// Whether `c` is a space, tab, line feed or carriage return: the whitespace JSON and
// XML allow between tokens.
export fn ascii_json_space(c UInt8) Bool {
	return c == b' ' or c == b'\t' or c == b'\n' or c == b'\r'
}

// The value of hex digit `c`, or -1 when it is not one.
export fn hex_value(c UInt8) Int {
	if c >= b'0' and c <= b'9' { return (c - b'0').to_int() }
	if c >= b'A' and c <= b'F' { return (c - b'A').to_int() + 10 }
	if c >= b'a' and c <= b'f' { return (c - b'a').to_int() + 10 }

	return -1
}

// The value of `count` hex digits at `at`, or null when fewer remain or any is not hex.
export fn parse_hex_digits(raw &Bytes, at, count UInt) Int? {
	if at + count > raw.length() { return null }

	var value = 0

	for i in at..(at + count) {
		digit := hex_value(raw[i])
		if digit < 0 { return null }

		value = (value << 4) | digit
	}

	return value
}

// Whether `raw` has `target` starting at `pos`.
export fn bytes_match_at(raw &Bytes, pos UInt, target &Bytes) Bool {
	return (
		pos + target.length() <= raw.length()
		and raw.view(pos, pos + target.length()) == target
	)
}

// The lowercase hex digit for `v` in 0..16.
export fn hex_lower_char(v Int) UInt8 {
	return (if v < 10 { 48 + v } else { 87 + v }).to_uint8_wrapping()
}

// The uppercase hex digit for `v` in 0..16.
export fn hex_upper_char(v Int) UInt8 {
	return (if v < 10 { 48 + v } else { 55 + v }).to_uint8_wrapping()
}

// `c` with `A`-`Z` lowered.
export fn ascii_lower(c UInt8) UInt8 {
	return if c >= b'A' and c <= b'Z' { c + 32 } else { c }
}

// Whether `data` contains an ASCII uppercase letter (`A`-`Z`).
export fn has_ascii_upper(data &Bytes) Bool {
	for i in 0..data.length() {
		b := data[i]
		if b >= b'A' and b <= b'Z' { return true }
	}

	return false
}

// The bytes with `A`-`Z` lowered; every other byte, UTF-8 sequences included, is
// unchanged.
export fn ascii_lower_bytes(data &Bytes) Bytes {
	if not has_ascii_upper(data) { return data.clone() }

	var out = BytesBuilder()
	out.reserve(data.length())
	for i in 0..data.length() {
		out.append(ascii_lower(data[i]))
	}
	return out.build()
}

// `c` with `a`-`z` raised.
export fn ascii_upper(c UInt8) UInt8 {
	return if c >= b'a' and c <= b'z' { c - 32 } else { c }
}

// The value of `c` as a digit in bases up to 36 (`0`-`9`, then `a`-`z` either case),
// or 36 when it is not one.
export fn radix_digit(c UInt8) Int {
	if c >= b'0' and c <= b'9' { return (c - b'0').to_int() }

	low := ascii_lower(c)
	if low >= b'a' and low <= b'z' { return (low - b'a').to_int() + 10 }

	return 36
}

// The value of the ASCII decimal digits `bv[vo, vo + vl)`, or null when the range
// is empty, holds a non-digit, or exceeds the `Int` range.
export fn decimal_value(hold bv &Bytes, vo, vl UInt) UInt? {
	if vl == 0 { return null }

	var val UInt = 0
	var k UInt = 0

	while k < vl {
		b := bv[vo + k]
		if b < b'0' or b > b'9' { return null }

		digit := (b - b'0').to_uint64()
		if val > (I64_MAX - digit) / 10 { return null }

		val = (val * 10) + digit
		k += 1
	}

	return val
}

// Whether `text` holds a NUL scalar, which no file name, path or environment text may.
export fn has_nul(text &String) Bool {
	return text.contains("\u{0}")
}

// The four hex digits of a code point or unit, zero padded; upper case when `upper`.
export fn hex4(code Int, upper Bool) String {
	digits := code.to_hex()
	return (if upper { digits.upper() } else { digits }).pad_start(4, "0")
}

// The offset of the first byte at or after `start` that is not ASCII (0x80 to 0xFF).
export fn first_non_ascii(data &Bytes, n, start UInt) UInt {
	var at = start
	high := Simd[UInt8, 32](fill: 128)

	while at + 32 <= n {
		lanes Simd[UInt8, 32] := data.load(at)
		bits := lanes.greater_equal_lanes(high).bitmask()
		if bits != 0 { return at + trailing_zeros(bits).to_uint64_wrapping() }

		at += 32
	}

	while at < n {
		if data[at] >= 128 { return at }

		at += 1
	}

	return n
}

// The offset of the first byte at or after `start` that ends a run of plain JSON string
// text: a control byte below 0x20, a double quote or a backslash.
export fn first_string_special(data &Bytes, n, start UInt) UInt {
	var at = start
	space := Simd[UInt8, 32](fill: b' ')
	quote := Simd[UInt8, 32](fill: b'"')
	slash := Simd[UInt8, 32](fill: b'\\')

	while at + 32 <= n {
		lanes Simd[UInt8, 32] := data.load(at)
		bits := ((lanes < space) | (lanes == quote) | (lanes == slash)).bitmask()
		if bits != 0 { return at + trailing_zeros(bits).to_uint64_wrapping() }

		at += 32
	}

	while at < n {
		c := data[at]
		if c < b' ' or c == b'"' or c == b'\\' { return at }

		at += 1
	}

	return n
}

// Which of 32 bytes are a control byte, a double quote, a backslash or DEL.
fn escape_lanes(lanes Simd[UInt8, 32]) Simd[Bool, 32] {
	space := Simd[UInt8, 32](fill: b' ')
	quote := Simd[UInt8, 32](fill: b'"')
	slash := Simd[UInt8, 32](fill: b'\\')
	delete := Simd[UInt8, 32](fill: b'\x7f')
	return (lanes < space) | (lanes == quote) | (lanes == slash) | (lanes == delete)
}

// Which of 32 bytes are `<`, `>`, `&`, or the lead byte of U+2028, U+2029 or a C1
// control.
fn markup_lanes(lanes Simd[UInt8, 32]) Simd[Bool, 32] {
	less := Simd[UInt8, 32](fill: b'<')
	greater := Simd[UInt8, 32](fill: b'>')
	amp := Simd[UInt8, 32](fill: b'&')
	lead := Simd[UInt8, 32](fill: 0xE2)
	c1 := Simd[UInt8, 32](fill: 0xC2)
	return (
		(lanes == less) | (lanes == greater) | (lanes == amp) | (lanes == lead)
		| (lanes == c1)
	)
}

// Whether the byte is one `escape_lanes` marks, or with `wide` one `markup_lanes`
// marks.
fn is_candidate(c UInt8, wide Bool) Bool {
	if c < b' ' or c == b'"' or c == b'\\' or c == b'\x7f' { return true }
	return wide and (c == b'<' or c == b'>' or c == b'&' or c == 0xE2 or c == 0xC2)
}

// The offset of the first byte at or after `start` that may need a JSON escape when
// writing: a control byte, a double quote, a backslash or DEL. With `wide` also the bytes
// `<`, `>`, `&`, and the lead bytes of U+2028, U+2029 and the C1 controls. A candidate is
// a superset of what needs an escape, so the caller checks the bytes it names.
export fn first_escape_candidate(data &Bytes, n, start UInt, wide Bool) UInt {
	var at = start

	while at + 32 <= n {
		lanes Simd[UInt8, 32] := data.load(at)
		hit := if wide {
			escape_lanes(lanes) | markup_lanes(lanes)
		} else {
			escape_lanes(lanes)
		}
		bits := hit.bitmask()
		if bits != 0 { return at + trailing_zeros(bits).to_uint64_wrapping() }

		at += 32
	}

	while at < n {
		if is_candidate(data[at], wide) { return at }

		at += 1
	}

	return n
}

// The offset of the first byte at or after `start` that HTML escapes in text or a
// quoted
// attribute: `"`, `&`, `'`, `<` or `>`.
export fn first_html_special(data &Bytes, n, start UInt) UInt {
	var at = start
	quote := Simd[UInt8, 32](fill: b'"')
	amp := Simd[UInt8, 32](fill: b'&')
	apostrophe := Simd[UInt8, 32](fill: b'\'')
	less := Simd[UInt8, 32](fill: b'<')
	greater := Simd[UInt8, 32](fill: b'>')

	while at + 32 <= n {
		lanes Simd[UInt8, 32] := data.load(at)
		hit := (
			(lanes == quote) | (lanes == amp) | (lanes == apostrophe) | (lanes == less)
			| (lanes == greater)
		)
		bits := hit.bitmask()
		if bits != 0 { return at + trailing_zeros(bits).to_uint64_wrapping() }

		at += 32
	}

	while at < n {
		c := data[at]
		if c == b'"' or c == b'&' or c == b'\'' or c == b'<' or c == b'>' { return at }

		at += 1
	}

	return n
}

// Equality of two byte sequences ignoring ASCII case.
export fn ascii_equal_fold_bytes(a, b &Bytes) Bool {
	if a.length() != b.length() { return false }

	for i in 0..a.length() {
		if ascii_lower(a[i]) != ascii_lower(b[i]) { return false }
	}
	return true
}

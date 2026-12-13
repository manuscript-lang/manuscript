// ASCII byte classes, conversions over byte codes, and decimal digit runs, shared by
// the text parsers.
import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	I64_MAX, NO_POS from "@std/internal/runtime/count.ms",
)

// The byte at `at` as an Int, or -1 past the end.
export fn byte_at(data &Bytes, at UInt) Int {
	if at >= data.length() { return -1 }
	return data.get(at).to_int()
}

// The escape character that starts every terminal control sequence.
export esc := "\u{1b}"

// Whether `c` is `0`-`9`.
export fn ascii_digit(c Int) Bool {
	return c >= 48 and c <= 57
}

// Whether `c` is `A`-`Z` or `a`-`z`.
export fn ascii_letter(c Int) Bool {
	return (c >= 65 and c <= 90) or (c >= 97 and c <= 122)
}

// Whether `c` is an ASCII digit or letter.
export fn ascii_alnum(c Int) Bool {
	return ascii_digit(c) or ascii_letter(c)
}

// Whether `c` is a space, tab, newline, vertical tab, form feed or carriage return.
export fn ascii_space(c Int) Bool {
	return c == 32 or (c >= 9 and c <= 13)
}

// Whether `c` is a space, tab, line feed or carriage return: the whitespace JSON and
// XML allow between tokens.
export fn ascii_json_space(c Int) Bool {
	return c == 32 or c == 9 or c == 10 or c == 13
}

// Whether `c` is a hex digit of either case.
export fn ascii_hex(c Int) Bool {
	return hex_value(c) >= 0
}

// The value of hex digit `c`, or -1 when it is not one.
export fn hex_value(c Int) Int {
	if c >= 48 and c <= 57 { return c - 48 }
	if c >= 65 and c <= 70 { return c - 55 }
	if c >= 97 and c <= 102 { return c - 87 }

	return -1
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
export fn ascii_lower(c Int) Int {
	return if c >= 65 and c <= 90 { c + 32 } else { c }
}

// The bytes with `A`-`Z` lowered; every other byte, UTF-8 sequences included, is
// unchanged.
export fn ascii_lower_bytes(data &Bytes) Bytes {
	var out = BytesBuilder()
	for i in 0..data.length() {
		out.append(ascii_lower(data.get(i).to_int()).to_uint8_wrapping())
	}
	return out.build()
}

// The text with `A`-`Z` lowered; other scalars, such as the Kelvin sign, are unchanged.
export fn ascii_lower_text(text &String) String {
	return ascii_lower_bytes(text.view_bytes()).decode_utf8() or ""
}

// `c` with `a`-`z` raised.
export fn ascii_upper(c Int) Int {
	return if c >= 97 and c <= 122 { c - 32 } else { c }
}

// The value of `c` as a digit in bases up to 36 (`0`-`9`, then `a`-`z` either case),
// or 36 when it is not one.
export fn radix_digit(c Int) Int {
	if ascii_digit(c) { return c - 48 }
	if ascii_letter(c) { return ascii_lower(c) - 87 }

	return 36
}

// The value of the ASCII decimal digits `bv[vo, vo + vl)`, or `NO_POS` when the range
// is empty, holds a non-digit, or exceeds the `Int` range.
export fn decimal_value(hold bv &Bytes, vo, vl UInt) UInt {
	if vl == 0 { return NO_POS }

	var val UInt = 0
	var k UInt = 0

	while k < vl {
		b := bv[vo + k]
		if b < b'0' or b > b'9' { return NO_POS }

		digit := (b - b'0').to_uint64()
		if val > (I64_MAX - digit) / 10 { return NO_POS }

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

// Equality ignoring ASCII case.
export fn ascii_equal_fold(a, b &String) Bool {
	ab := a.view_bytes()
	bb := b.view_bytes()
	if ab.length() != bb.length() { return false }

	for i in 0..ab.length() {
		if ascii_lower(ab.get(i).to_int()) != ascii_lower(bb.get(i).to_int()) {
			return false
		}
	}
	return true
}

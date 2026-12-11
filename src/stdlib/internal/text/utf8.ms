import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	to_u8 from "@std/internal/c/int.ms",
)

// The lead byte base and the divisor that leaves the first 6-bit group, by encoded
// size.
UTF8_LEAD := [0, 0, 0xC0, 0xE0, 0xF0]
UTF8_DIVISOR := [1, 1, 64, 4096, 262144]

// Appends the UTF-8 encoding of scalar value `scalar`, which must be at most U+10FFFF.
export fn append_utf8(var out &BytesBuilder, scalar Int) Void {
	size := utf8_width(scalar)
	var divisor = UTF8_DIVISOR[size]
	out.append(to_u8(UTF8_LEAD[size] + scalar / divisor))

	while divisor > 1 {
		divisor /= 64
		out.append(to_u8(0x80 + scalar / divisor % 64))
	}
}

// The number of bytes in the UTF-8 encoding of `scalar`; zero for a negative value.
export fn utf8_width(scalar Int) UInt {
	if scalar < 0 { return 0 }
	if scalar < 0x80 { return 1 }
	if scalar < 0x800 { return 2 }
	if scalar < 0x10000 { return 3 }

	return 4
}

// The bytes of the sequence that `lead` starts: 1 for ASCII, 2 to 4 for a lead byte,
// and 0 for a byte that starts no shortest-form scalar.
export fn utf8_sequence_size(lead Int) UInt {
	if lead < 0x80 { return 1 }
	if lead < 0xC2 or lead > 0xF4 { return 0 }
	if lead < 0xE0 { return 2 }

	return if lead < 0xF0 { 3 } else { 4 }
}

// `utf8_decode` results; a scalar is nonnegative, so these cannot collide with one.
export UTF8_INCOMPLETE := -1
export UTF8_INVALID := -2

// A decoded scalar and the bytes it took.
export type Utf8Rune {
	rune Int
	width UInt
}

// The scalar at `bytes[at]` and its width, or U+FFFD with width 1 for invalid or
// truncated UTF-8, so a scan always moves forward.
export fn decode_rune(bytes &Bytes, at, n UInt) Utf8Rune {
	lead := bytes[at].to_int()
	if lead < 0x80 { return Utf8Rune(lead, 1) }

	size := utf8_sequence_size(lead)
	rune := decode_sequence(bytes, at, n, lead, size)
	if rune < 0 { return Utf8Rune(0xFFFD, 1) }

	return Utf8Rune(rune, size)
}

// Decodes the strict, shortest-form scalar at `start` using only bytes before `stop`.
// Returns the scalar, `UTF8_INCOMPLETE` when the bytes are a proper prefix of one, or
// `UTF8_INVALID` for a malformed or overlong sequence, a surrogate or a value past
// U+10FFFF.
export fn utf8_decode(data &Bytes, start, stop UInt) Int {
	if start >= stop { return UTF8_INCOMPLETE }

	lead := data[start].to_int()
	if lead < 0x80 { return lead }

	return decode_sequence(data, start, stop, lead, utf8_sequence_size(lead))
}

// Decodes the multibyte sequence that `lead`, of encoded `size`, starts at `start`.
fn decode_sequence(data &Bytes, start, stop UInt, lead Int, size UInt) Int {
	if size == 0 { return UTF8_INVALID }
	if start + size > stop { return truncated(data, start, stop, lead) }

	second := data[start + 1].to_int()
	if not second_fits(lead, second) { return UTF8_INVALID }
	if size == 2 { return (lead & 0x1F) * 64 + (second & 0x3F) }

	third := data[start + 2].to_int()
	if (third & 0xC0) != 0x80 { return UTF8_INVALID }
	if size == 3 {
		return (lead & 0x0F) * 4096 + (second & 0x3F) * 64 + (third & 0x3F)
	}

	fourth := data[start + 3].to_int()
	if (fourth & 0xC0) != 0x80 { return UTF8_INVALID }

	return (
		(lead & 0x07) * 262144 + (second & 0x3F) * 4096 + (third & 0x3F) * 64
		+ (fourth & 0x3F)
	)
}

// A sequence cut off by `stop`: `UTF8_INCOMPLETE` when the bytes before `stop` could
// still begin a scalar, otherwise `UTF8_INVALID`.
fn truncated(data &Bytes, start, stop UInt, lead Int) Int {
	if start + 1 < stop and not second_fits(lead, data[start + 1].to_int()) {
		return UTF8_INVALID
	}

	for at in (start + 2)..stop {
		if (data[at].to_int() & 0xC0) != 0x80 { return UTF8_INVALID }
	}
	return UTF8_INCOMPLETE
}

// Whether `byte` may follow `lead` as its second byte: a continuation byte, narrowed
// after 0xE0 and 0xF0 to rule out overlong forms, after 0xED to rule out surrogates and
// after 0xF4 to stop at U+10FFFF.
fn second_fits(lead, byte Int) Bool {
	if (byte & 0xC0) != 0x80 { return false }

	return match lead {
		0xE0 => byte >= 0xA0
		0xED => byte <= 0x9F
		0xF0 => byte >= 0x90
		0xF4 => byte <= 0x8F
		_ => true
	}
}

// The one-based line and scalar column of a byte offset in UTF-8 text.
export type TextPlace {
	line, column Int
}

// The place of byte offset `at` in `data`; an offset past the end is the end.
export fn place_of(data &Bytes, at UInt) TextPlace {
	var line = 1
	var column = 1
	end := if at < data.length() { at } else { data.length() }

	for index in 0..end {
		b := data[index]

		if b == 10 {
			line += 1
			column = 1
		} else if b < 128 or b >= 192 {
			column += 1
		}
	}

	return TextPlace(line: line, column: column)
}

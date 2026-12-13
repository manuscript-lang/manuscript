// Byte scans that read a vector of bytes at a time: the first byte of a kind, as an
// offset. Each takes the bytes, the length `n` to scan (at most the byte length) and
// the offset to start at, and returns `n` when no byte matches.
import (
	Bytes from "@std/bytes.ms",
	trailing_zeros from "@std/math/bits.ms",
)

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

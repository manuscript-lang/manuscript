import (
	BytesBuilder from "@std/bytes.ms",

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

// The number of bytes in the UTF-8 encoding of `scalar`.
export fn utf8_width(scalar Int) UInt {
	if scalar < 0x80 { return 1 }
	if scalar < 0x800 { return 2 }
	if scalar < 0x10000 { return 3 }

	return 4
}

import BytesBuilder from "@std/bytes.ms"

// The lead byte base and the divisor that leaves the first 6-bit group, by encoded
// size.
UTF8_LEAD := [0, 0, 0xC0, 0xE0, 0xF0]
UTF8_DIVISOR := [1, 1, 64, 4096, 262144]

// A byte from a count already known to be 0 through 255.
fn low_byte(n Int) UInt8 {
	return n.to_uint8() or 0
}

// Appends the UTF-8 encoding of scalar value `scalar`, which must be at most U+10FFFF.
export fn append_utf8(var out BytesBuilder, scalar Int) Void {
	size := if scalar < 0x80 {
		1
	} else if scalar < 0x800 {
		2
	} else if scalar < 0x10000 {
		3
	} else {
		4
	}
	var divisor = UTF8_DIVISOR[size]
	out.append(low_byte(UTF8_LEAD[size] + scalar / divisor))

	while divisor > 1 {
		divisor /= 64
		out.append(low_byte(0x80 + scalar / divisor % 64))
	}
}

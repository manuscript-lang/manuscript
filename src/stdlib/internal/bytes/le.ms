import BytesBuilder from "@std/bytes.ms"

// Appends the low 16 bits of `value`, little-endian.
export fn put16(var out &BytesBuilder, value UInt) Void {
	out.append_uint16_le(value.to_uint16_wrapping())
}

// Appends the low 32 bits of `value`, little-endian.
export fn put32(var out &BytesBuilder, value UInt) Void {
	out.append_uint32_le(value.to_uint32_wrapping())
}

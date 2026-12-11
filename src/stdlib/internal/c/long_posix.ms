// Conversions to and from C `long` and `unsigned long`, which are 64 bits on Linux and
// macOS (`CLong` is `Int64`).

// `value` as a C `long`, or null when it does not fit.
export fn to_clong(value Int) Int64? {
	return value
}

// A 32-bit value as a C `unsigned long`.
export fn ulong_of(value UInt32) UInt64 {
	return value.to_uint64()
}

// The low 32 bits of a C `unsigned long`.
export fn ulong_low32(value UInt64) UInt32 {
	return (value & 4294967295).to_uint32() or 0
}

// Conversions to and from C `long` and `unsigned long`, which are 32 bits on Windows
// (`CLong` is `Int32` there).

// `value` as a C `long`, or null when it does not fit.
export fn to_clong(value Int) Int32? {
	return value.to_int32()
}

// A 32-bit value as a C `unsigned long`.
export fn ulong_of(value UInt32) UInt32 {
	return value
}

// The low 32 bits of a C `unsigned long`.
export fn ulong_low32(value UInt32) UInt32 {
	return value
}

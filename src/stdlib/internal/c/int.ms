// Integer conversions for native calls; an out-of-range value becomes 0.
import CSize from "@std/c.ms"

export fn to_csize(value UInt) CSize {
	return value
}

// A count returned by a C call as a signed int: a negative value (failure) reads as 0.
export fn count_of(value Int) UInt {
	return value.to_uint64() or 0
}

export fn to_u8(value Int) UInt8 {
	return value.to_uint8() or 0
}

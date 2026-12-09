// Int to C integer conversions for native calls; an out-of-range value becomes 0.
import CInt, CSize, CUInt from "@std/c.ms"

export fn to_cint(value Int) CInt {
	return value.to_int32() or 0
}

export fn to_cuint(value Int) CUInt {
	return value.to_uint32() or 0
}

// A negative size becomes 0.
export fn to_csize(value Int) CSize {
	return (if value > 0 { value } else { 0 }).to_uint64() or 0
}

export fn to_u8(value Int) UInt8 {
	return value.to_uint8() or 0
}

// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CSize, CULong, ConstPtr, bytes_ptr from "@std/c.ms",

	ulong_low32, ulong_of from "@std/internal/c/long.ms",
)

extern fn crc32_z(crc CULong, buf ConstPtr[UInt8], len CSize) CULong

extern fn adler32_z(adler CULong, buf ConstPtr[UInt8], len CSize) CULong

export fn zlib_crc32(crc UInt32, data &Bytes) UInt32 {
	return ulong_low32(crc32_z(ulong_of(crc), bytes_ptr(data), data.length()))
}

export fn zlib_adler32(adler UInt32, data &Bytes) UInt32 {
	return ulong_low32(adler32_z(ulong_of(adler), bytes_ptr(data), data.length()))
}

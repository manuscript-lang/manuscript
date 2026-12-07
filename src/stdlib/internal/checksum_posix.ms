// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CSize, ConstPtr, bytes_ptr from "@std/c.ms",
)

extern fn crc32_z(crc UInt64, buf ConstPtr[UInt8], len CSize) UInt64

extern fn adler32_z(adler UInt64, buf ConstPtr[UInt8], len CSize) UInt64

export fn zlib_crc32(crc UInt32, data Bytes) UInt32 {
	return (
		crc32_z(
			crc.to_int().to_uint64() or 0,
			bytes_ptr(data),
			data.length().to_uint64() or 0,
		).to_uint32()
		or 0
	)
}

export fn zlib_adler32(adler UInt32, data Bytes) UInt32 {
	return (
		adler32_z(
			adler.to_int().to_uint64() or 0,
			bytes_ptr(data),
			data.length().to_uint64() or 0,
		).to_uint32()
		or 0
	)
}

// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	CSize, ConstPtr, bytes_ptr from "@std/c.ms",
)

extern fn crc32_z(crc UInt32, buf ConstPtr[UInt8], len CSize) UInt32

extern fn adler32_z(adler UInt32, buf ConstPtr[UInt8], len CSize) UInt32

export fn zlib_crc32(crc UInt32, data Bytes) UInt32 {
	return crc32_z(crc, bytes_ptr(data), data.length().to_uint64() or 0)
}

export fn zlib_adler32(adler UInt32, data Bytes) UInt32 {
	return adler32_z(adler, bytes_ptr(data), data.length().to_uint64() or 0)
}

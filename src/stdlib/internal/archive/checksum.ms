// ms: allow_effect ffi

import Bytes from "@std/bytes.ms"

extern fn ms_zlib_crc32(crc UInt32, data Bytes) UInt32

extern fn ms_zlib_adler32(adler UInt32, data Bytes) UInt32

export fn zlib_crc32(crc UInt32, data &Bytes) UInt32 {
	return ms_zlib_crc32(crc, data)
}

export fn zlib_adler32(adler UInt32, data &Bytes) UInt32 {
	return ms_zlib_adler32(adler, data)
}

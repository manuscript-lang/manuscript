// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",

	ms_zlib_adler32, ms_zlib_crc32 from "@std/internal/abi/crypto.ms",
)

export fn zlib_crc32(crc UInt32, data &Bytes) UInt32 {
	return ms_zlib_crc32(crc, data)
}

export fn zlib_adler32(adler UInt32, data &Bytes) UInt32 {
	return ms_zlib_adler32(adler, data)
}

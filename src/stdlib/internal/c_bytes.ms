import (
	Bytes from "@std/bytes.ms",
	ConstPtr from "@std/c.ms",
)

// Copies `len` bytes starting at `src` into a fresh `Bytes` value.
// ms: effect ffi
export extern fn msrt_bytes_from_ptr(src ConstPtr[UInt8], len UInt) Bytes

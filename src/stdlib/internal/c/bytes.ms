// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	ConstPtr from "@std/c.ms",
)

// Copies `len` bytes starting at `src` into a fresh `Bytes` value.
// ms: effect ffi
export extern fn msrt_bytes_from_ptr[T](src ConstPtr[T], len UInt) Bytes

// A `count`-byte list with unspecified contents; `list_ptr` hands the buffer to a plain
// C function to fill in place, and the caller truncates it to the bytes C wrote before
// anything reads it.
// ms: effect ffi
export extern fn msrt_bytes_buffer(count UInt) List[UInt8]

// Adopts a native's buffer as `Bytes` without a copy; the native keeps no claim on it.
// ms: effect ffi
export extern fn msrt_bytes_adopt(ptr, len, cap UInt) Bytes

// The list's buffer as `Bytes`, taken without a copy.
// ms: effect ffi
export extern fn msrt_list_into_bytes(move list List[UInt8]) Bytes

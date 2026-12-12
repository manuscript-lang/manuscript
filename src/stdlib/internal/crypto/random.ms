// ms: allow_effect ffi
// ms: allow_effect std.random.read

import (
	Bytes from "@std/bytes.ms",

	ms_random_bytes from "@std/internal/abi/crypto.ms",
)

// The operating system's entropy: exactly `count` bytes, `count` from 0 through 16 MiB.
export fn entropy_bytes(count UInt) Bytes! {
	return ms_random_bytes(count.to_int() or -1)
}

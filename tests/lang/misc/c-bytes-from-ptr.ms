// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	c_memory from "@std/c.ms",
	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	expect_equal from "@std/test/test.ms",
)

test "msrt_bytes_from_ptr copies zero, small, and multi-KB buffers independently" {
	var mem = c_memory[UInt8](4096)?
	empty := msrt_bytes_from_ptr(mem.pointer().as_const(), 0)
	expect_equal(empty.length(), 0)?

	neg := msrt_bytes_from_ptr(mem.pointer().as_const(), -5)
	expect_equal(neg.length(), 0)?

	for i in 0..4096 {
		mem.set(i, ((i * 7 + 3) % 251).to_uint8() or 0)
	}
	copied := msrt_bytes_from_ptr(mem.pointer().as_const(), 4096)
	expect_equal(copied.length(), 4096)?
	expect_equal(copied.get(0).to_int(), 3)?
	expect_equal(copied.get(4095).to_int(), (4095 * 7 + 3) % 251)?

	// Mutating the C buffer after the copy leaves the returned Bytes unchanged.
	mem.set(0, 255)
	mem.set(4095, 255)
	expect_equal(copied.get(0).to_int(), 3)?
	expect_equal(copied.get(4095).to_int(), (4095 * 7 + 3) % 251)?

	small := msrt_bytes_from_ptr(mem.pointer().as_const(), 1)
	expect_equal(small.length(), 1)?
	expect_equal(small.get(0).to_int(), 255)?
	mem.close()
}

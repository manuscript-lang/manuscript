// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	Bytes from "@std/bytes.ms",
	c_memory from "@std/c.ms",
	expect_equal from "@std/test/test.ms",
)

test "CMemory.to_bytes copies zero, small, and multi-KB buffers independently" {
	var mem = c_memory[UInt8](4096)?
	empty := c_memory[UInt8](0)?.to_bytes()
	expect_equal(empty.length(), 0)?

	i_end UInt := 4096
	for i in 0..i_end {
		mem.set(i, ((i * 7 + 3) % 251).to_uint8() or 0)
	}

	copied := mem.to_bytes()
	expect_equal(copied.length(), 4096)?
	expect_equal(copied.get(0).to_int(), 3)?
	expect_equal(copied.get(4095).to_int(), (4095 * 7 + 3) % 251)?

	// Mutating the C buffer after the copy leaves the returned Bytes unchanged.
	mem.set(0, 255)
	mem.set(4095, 255)
	expect_equal(copied.get(0).to_int(), 3)?
	expect_equal(copied.get(4095).to_int(), (4095 * 7 + 3) % 251)?

	var one = c_memory[UInt8](1)?
	one.set(0, 255)
	small := one.to_bytes()
	expect_equal(small.length(), 1)?
	expect_equal(small.get(0).to_int(), 255)?
}

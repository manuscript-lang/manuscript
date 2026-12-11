// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	CChar, CInt, CLong, CSize, ConstPtr, Ptr, c_memory, c_str from "@std/c.ms",
	expect_true from "@std/test/test.ms",
)

extern fn snprintf(buf Ptr[CChar], size CSize, fmt ConstPtr[CChar], ...) CInt

fn format_int(fmt &String, value CInt) String! {
	mem := c_memory[CChar](64)?
	pattern := c_str(fmt)?
	written := snprintf(mem.pointer(), 64, pattern.pointer(), value)
	return ok(
		mem.to_bytes().view(
			0, written.to_int().to_uint64() or 0
		).decode_utf8() or ""
	)
}

test "variadic call passes an int" {
	expect_true(format_int("n=%d", 42)? == "n=42")?
}

test "variadic call passes literals, longs, strings, doubles, and many arguments" {
	mem := c_memory[CChar](128)?
	pattern := c_str("%d %ld %s %.2f %d %d %d %d %d")?
	text := c_str("hi")?
	wide CLong := -9
	half Float64 := 2.5
	last CInt := 5
	written := snprintf(
		mem.pointer(), 128, pattern.pointer(), 7, wide, text.pointer(), half, 1, 2, 3,
		4, last
	)
	expect_true(written == 22)?
	expect_true(
		mem.to_bytes().view(
			0, (written.to_int().to_uint64() or 0)
		).decode_utf8() == "7 -9 hi 2.50 1 2 3 4 5"
	)?
}

test "variadic call with a literal double and no extra arguments" {
	mem := c_memory[CChar](32)?
	pattern := c_str("%.1f|")?
	written := snprintf(mem.pointer(), 32, pattern.pointer(), 1.5)
	expect_true(
		mem.to_bytes().view(
			0, written.to_int().to_uint64() or 0
		).decode_utf8() == "1.5|"
	)?

	plain := c_str("plain")?
	none := snprintf(mem.pointer(), 32, plain.pointer())
	expect_true(none == 5)?
}

test "variadic call promotes narrow integers and Float32 like C" {
	mem := c_memory[CChar](64)?
	pattern := c_str("%d %d %u %u %.2f")?
	a Int8 := -3
	b Int16 := -300
	c UInt8 := 250
	d UInt16 := 65000
	e Float32 := 1.5
	written := snprintf(mem.pointer(), 64, pattern.pointer(), a, b, c, d, e)
	expect_true(
		mem.to_bytes().view(
			0, written.to_int().to_uint64() or 0
		).decode_utf8() == "-3 -300 250 65000 1.50"
	)?
}

test "variadic call passes more floats and integers than registers" {
	mem := c_memory[CChar](256)?
	pattern := c_str(
		"%d %.1f %d %.1f %d %.1f %d %.1f %d %.1f %d %.1f %d %.1f %d %.1f %d %.1f %d %.1f"
	)?
	written := snprintf(
		mem.pointer(), 256, pattern.pointer(), 1, 1.5, 2, 2.5, 3, 3.5, 4, 4.5, 5, 5.5,
		6, 6.5, 7, 7.5, 8, 8.5, 9, 9.5, 10, 10.5
	)
	expect_true(
		mem.to_bytes().view(
			0, written.to_int().to_uint64() or 0
		).decode_utf8() == "1 1.5 2 2.5 3 3.5 4 4.5 5 5.5 6 6.5 7 7.5 8 8.5 9 9.5 10 10.5"
	)?
}

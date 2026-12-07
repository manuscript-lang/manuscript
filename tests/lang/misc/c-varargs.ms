// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	CChar, CInt, CLong, CSize, ConstPtr, Ptr, c_memory, c_str from "@std/c.ms",
	expect_true from "@std/test/test.ms",
)

extern fn c_snprintf(
	buf Ptr[CChar],
	size CSize,
	fmt ConstPtr[CChar],
	...,
) CInt from "snprintf"

fn format_int(fmt String, value CInt) String! {
	mem := c_memory[CChar](64)?
	pattern := c_str(fmt)?
	written := c_snprintf(mem.pointer(), 64, pattern.pointer(), value)
	return ok(mem.to_bytes().decode_utf8_range(0, written.to_int()) or "")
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
	written := c_snprintf(
		mem.pointer(),
		128,
		pattern.pointer(),
		7,
		wide,
		text.pointer(),
		half,
		1,
		2,
		3,
		4,
		last,
	)
	expect_true(written == 22)?
	expect_true(
		mem.to_bytes().decode_utf8_range(
			0,
			written.to_int(),
		) == "7 -9 hi 2.50 1 2 3 4 5"
	)?
}

test "variadic call with a literal double and no extra arguments" {
	mem := c_memory[CChar](32)?
	pattern := c_str("%.1f|")?
	written := c_snprintf(mem.pointer(), 32, pattern.pointer(), 1.5)
	expect_true(mem.to_bytes().decode_utf8_range(0, written.to_int()) == "1.5|")?

	plain := c_str("plain")?
	none := c_snprintf(mem.pointer(), 32, plain.pointer())
	expect_true(none == 5)?
}

// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	CChar,
	CErrno,
	CInt,
	CLastError,
	CSize,
	ConstPtr,
	Ptr,
	c_align,
	c_memory,
	c_size,
	c_str from "@std/c.ms",
	expect_true from "@std/test/test.ms",
)

extern fn my_abs(x CInt) CInt from "abs"

extern fn my_strlen(s ConstPtr[CChar]) CSize from "strlen"

extern fn c_fopen_errno(path, mode ConstPtr[CChar]) CErrno[Ptr[Void]?] from "fopen"

extern fn c_fopen_lasterr(
	path,
	mode ConstPtr[CChar],
) CLastError[Ptr[Void]?] from "fopen"

extern packed type PackedHdr {
	tag UInt8
	value UInt32
	tail UInt8
}

extern union IntOrBytes {
	u UInt32
	b[4] UInt8
}

test "extern fn from link symbol" {
	expect_true(my_abs(-42) == 42)?

	s := c_str("hello world")?
	expect_true(my_strlen(s.pointer()) == 11)?
}

test "extern packed type layout and memory" {
	expect_true(c_size[PackedHdr]() == 6)?
	expect_true(c_align[PackedHdr]() == 1)?

	z := PackedHdr()
	expect_true(z.tag == 0 and z.value == 0 and z.tail == 0)?

	p := PackedHdr(tag: 7, value: 0x12345678, tail: 9)
	expect_true(p.tag == 7 and p.value == 0x12345678 and p.tail == 9)?

	var mem = c_memory[PackedHdr](2)?
	mem.set(0, p)
	mem.set(1, PackedHdr(tag: 1, value: 2, tail: 3))

	got0 := mem.get(0)
	got1 := mem.get(1)
	expect_true(got0.tag == 7 and got0.value == 0x12345678 and got0.tail == 9)?
	expect_true(got1.tag == 1 and got1.value == 2 and got1.tail == 3)?
}

test "extern union construction, read, and write" {
	expect_true(c_size[IntOrBytes]() == 4)?
	expect_true(c_align[IntOrBytes]() == 4)?

	z := IntOrBytes()
	expect_true(z.u == 0)?

	v := IntOrBytes(u: 0x04030201)
	expect_true(v.u == 0x04030201)?
	expect_true(v.b[0] == 1 and v.b[1] == 2 and v.b[2] == 3 and v.b[3] == 4)?

	var m = IntOrBytes()
	m.b = [10, 20, 30, 40]
	expect_true(m.b[0] == 10 and m.b[3] == 40)?
	m.u = 0x11223344
	expect_true(m.u == 0x11223344 and m.b[0] == 0x44 and m.b[3] == 0x11)?
}

test "CErrno and CLastError capture" {
	missing := c_str("/nonexistent_ms_stage4a_test_file_xyz")?
	mode := c_str("r")?
	r1 := c_fopen_errno(missing.pointer(), mode.pointer())
	expect_true(r1.value == null)?
	expect_true(r1.code != 0)?

	r2 := c_fopen_lasterr(missing.pointer(), mode.pointer())
	expect_true(r2.value == null)?
	expect_true(r2.code != 0)?
}

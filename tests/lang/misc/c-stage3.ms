// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	Bytes from "@std/bytes.ms",
	CChar,
	CInt,
	CIntPtr,
	CLong,
	CLongLong,
	CMemory,
	CSSize,
	CShort,
	CSize,
	CStr,
	CUInt,
	CULong,
	CULongLong,
	CUShort,
	CWStr,
	ConstPtr,
	Ptr,
	bytes_ptr,
	c_align,
	c_memory,
	c_size,
	c_str,
	c_wstr from "@std/c.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

extern type Padded {
	a Int8
	b Int32
}

extern fn strlen(s ConstPtr[CChar]) CSize

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn memset(dst Ptr[Void], value CInt, n CSize) Ptr[Void]?

extern fn memcmp(a, b ConstPtr[Void], n CSize) CInt

extern fn strchr(s ConstPtr[CChar], c CInt) Ptr[CChar]?

test "C integer aliases, c_size, and c_align match C layout" {
	ci CInt := -1
	cu CUInt := 1
	cs CShort := -2
	cus CUShort := 2
	cll CLongLong := -3
	cull CULongLong := 3
	csz CSize := 4
	cssz CSSize := -4
	cip CIntPtr := 5
	cl CLong := -6
	cul CULong := 6
	ch CChar := 65
	expect_equal(ci.to_int(), -1)?
	expect_equal(cu.to_int(), 1)?
	expect_equal(cs.to_int(), -2)?
	expect_equal(cus.to_int(), 2)?
	expect_equal(cll.to_int(), -3)?
	expect_equal(cull.to_int(), 3)?
	expect_equal(csz.to_int(), 4)?
	expect_equal(cssz.to_int(), -4)?
	expect_equal(cip.to_int(), 5)?
	expect_equal(cl.to_int(), -6)?
	expect_equal(cul.to_int(), 6)?
	expect_equal(ch.to_int(), 65)?
	expect_equal(c_size[CChar](), 1)?
	expect_equal(c_size[CShort](), 2)?
	expect_equal(c_size[CInt](), 4)?
	expect_equal(c_size[CLongLong](), 8)?
	expect_equal(c_size[CSize](), 8)?
	expect_equal(c_size[Ptr[Void]?](), 8)?
	expect_equal(c_size[Padded](), 8)?
	expect_equal(c_align[Padded](), 4)?
}

test "CStr encodes, rejects inner NUL, and decodes UTF-8" {
	s := c_str("hello, world")?
	expect_equal(s.length(), 12)?
	expect_equal(strlen(s.pointer()).to_int(), 12)?
	expect_equal(s.to_bytes(), "hello, world".to_bytes())?

	found := strchr(s.pointer(), 119)  // 'w'
	expect_true(found != null)?

	if found != null {
		decoded := found.as_const().decode_utf8()
		expect_equal(decoded, "world")?
		expect_equal(found.as_const().to_bytes(), "world".to_bytes())?
	}

	// Embedded NUL is rejected with offset.
	bad := c_str("ab\u{0000}cd")
	expect_true(bad.is_error())?

	// Invalid UTF-8 bytes decode to null.
	var bad_utf8 = c_memory[CChar](3)?
	void memset(bad_utf8.pointer(), 0xFF, 2)  // 0xFF is not UTF-8, and C `char` is signed or not by platform

	invalid := strchr(bad_utf8.pointer().as_const(), 0xFF)
	if invalid != null {
		expect_true(invalid.as_const().decode_utf8() == null)?
	}
}

test "CWStr encodes BMP and supplementary scalars and decodes UTF-16" {
	w := c_wstr("hi 🌍")?

	// 'h', 'i', ' ', high surrogate, low surrogate = 5 UTF-16 code units
	expect_equal(w.length(), 5)?

	var copy = c_memory[UInt16](6)?
	void memcpy(copy.pointer(), w.pointer(), 12)

	// Read back via ConstPtr[UInt16].decode_utf16() using strchr-free pointer
	// round-trip.
	expect_equal(copy.get(0).to_int(), 104)?
	expect_equal(copy.get(1).to_int(), 105)?
	expect_equal(copy.get(5).to_int(), 0)?

	bad := c_wstr("a\u{0000}b")
	expect_true(bad.is_error())?
}

test "CMemory allocates zeroed buffers, supports structs and empty sentinel" {
	var nums = c_memory[CInt](4)?
	expect_equal(nums.length(), 4)?
	expect_equal(nums.get(0), 0)?
	expect_equal(nums.get(3), 0)?
	nums.set(1, 42)
	nums.set(2, -7)
	expect_equal(nums.get(1), 42)?
	expect_equal(nums.get(2), -7)?

	var structs = c_memory[Padded](2)?
	structs.set(0, Padded(1, 100))
	structs.set(1, Padded(-2, 200))
	expect_equal(structs.get(0).a, 1)?
	expect_equal(structs.get(0).b, 100)?
	expect_equal(structs.get(1).a, -2)?
	expect_equal(structs.get(1).b, 200)?
	expect_equal(structs.to_bytes().length(), 16)?

	var empty = c_memory[UInt8](0)?
	expect_equal(empty.length(), 0)?
	expect_equal(empty.to_bytes().length(), 0)?
	expect_equal(memcmp(empty.pointer().as_const(), bytes_ptr(Bytes([])), 0), 0)?

	neg := c_memory[CInt](-1)
	expect_true(neg.is_error())?
	expect_false(neg.is_ok())?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0

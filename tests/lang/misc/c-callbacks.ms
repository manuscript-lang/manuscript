// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi

import (
	CChar, CFn, CInt, CShort, CSize, ConstPtr, Ptr, c_fn, c_memory from "@std/c.ms",
	expect_true from "@std/test/test.ms",
)

extern fn c_qsort(
	base Ptr[CInt],
	count,
	width CSize,
	compare CFn[fn(ConstPtr[CInt], ConstPtr[CInt]) CInt],
) Void from "qsort"

extern fn c_qsort_short(
	base Ptr[CShort],
	count,
	width CSize,
	compare CFn[fn(ConstPtr[CShort], ConstPtr[CShort]) CInt],
) Void from "qsort"

fn ascending(a, b ConstPtr[CInt]) CInt {
	left := a.read()
	right := b.read()
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

fn descending(a, b ConstPtr[CInt]) CInt => ascending(b, a)

fn sorted(
	values List[CInt],
	compare CFn[fn(ConstPtr[CInt], ConstPtr[CInt]) CInt],
) List[CInt]! {
	var mem = c_memory[CInt](values.length())?
	for i in 0..values.length() { mem.set(i, values[i]) }
	c_qsort(mem.pointer(), values.length().to_uint64() or 0, 4, compare)

	var out = List[CInt]()
	for i in 0..values.length() { out.append(mem.get(i)) }
	return ok(out)
}

test "C calls a Manuscript function back through c_fn" {
	result := sorted([5, 1, 4, 2, 3], c_fn(ascending))?
	expect_true(result == [1, 2, 3, 4, 5])?
}

test "two callbacks of one signature are different functions" {
	up := c_fn(ascending)
	down := c_fn(descending)
	expect_true(not up.equals(down))?
	expect_true(up.equals(c_fn(ascending)))?

	result := sorted([5, 1, 4, 2, 3], down)?
	expect_true(result == [5, 4, 3, 2, 1])?
}

fn add(a, b CInt) CInt => a + b

test "a CFn is called through the C ABI" {
	sum := c_fn(add)
	expect_true(sum(2, 3) == 5)?
}

fn negate_char(value CChar) CChar => -value

fn widen_short(a CShort, flag Bool) CShort => if flag { a } else { -a }

fn ascending_short(a, b ConstPtr[CShort]) CInt {
	left := a.read()
	right := b.read()
	if left < right { return -1 }
	if left > right { return 1 }

	return 0
}

test "narrow C parameters and results keep their value and sign" {
	negate := c_fn(negate_char)
	expect_true(negate(5) == -5)?
	expect_true(negate(-128 + 1) == 127)?

	pick := c_fn(widen_short)
	expect_true(pick(-300, true) == -300)?
	expect_true(pick(-300, false) == 300)?
}

test "C sorts 16-bit values through a callback" {
	var mem = c_memory[CShort](4)?
	mem.set(0, 300)
	mem.set(1, -2)
	mem.set(2, 7)
	mem.set(3, -300)
	c_qsort_short(mem.pointer(), 4, 2, c_fn(ascending_short))
	expect_true(mem.get(0) == -300 and mem.get(3) == 300)?
}

fn scale(count CInt, factor Float32, offset Float64) Float32 {
	extra := offset.to_float32() or 0.0
	return factor * count.to_float32() + extra
}

test "C floats cross a callback in both directions" {
	scaled := c_fn(scale)
	expect_true(scaled(4, 2.5, 0.5) == 10.5)?
}

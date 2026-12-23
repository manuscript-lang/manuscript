// conform: tags=ownership,interfaces,promises,testing,tier-core
// conform: phase=test
// ms: allow_effect ffi
// Regression tests for Round 8 compiler fixes:
// 1. C layout parity for extern packed type, nested extern type, [N]CStruct,
//    pointer_to/const_pointer_to, ConstPtr.copy, and var extern union Bool/Packed
// 2. opt_loop UInt64->Int conversion preserving signed overflow checks
// 3. msrt_unwinding() guards in vtable, bound-method, and close-slot thunks
import (
	CSize, ConstPtr, Ptr, c_memory, c_size, const_pointer_to,
	pointer_to from "@std/c.ms",
	promise from "@std/concurrency/promise.ms",
	panic from "@std/core.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern packed type Packed {
	a UInt8
	b UInt32
}

extern type Inner {
	a UInt32
	b UInt8
}

extern type Outer {
	x Inner
	y UInt8
}

extern union U {
	i UInt8
	b Bool
	p Packed
}

test "C layout parity for packed, nested extern, array, pointer_to, and var union" {
	expect_equal(c_size[Packed](), 5)?
	expect_equal(c_size[Outer](), 12)?

	// ConstPtr.copy uses C stride (5 for Packed, 12 for Outer), not over-reading.
	var pmem = c_memory[Packed](2)?
	pmem.set(0, Packed(a: 1, b: 0x11223344))
	pmem.set(1, Packed(a: 2, b: 0x55667788))

	praw := memcpy(pmem.pointer(), pmem.pointer().as_const(), 0)
	expect_true(praw != null)?

	if praw != null {
		pptr Ptr[Packed] := praw
		pcopied := pptr.as_const().copy(2)
		expect_equal(pcopied.length(), 2)?
		expect_equal(pcopied[0].a, 1)?
		expect_equal(pcopied[0].b, 0x11223344)?
		expect_equal(pcopied[1].a, 2)?
		expect_equal(pcopied[1].b, 0x55667788)?
	}

	var omem = c_memory[Outer](2)?
	omem.set(0, Outer(x: Inner(a: 10, b: 20), y: 30))
	omem.set(1, Outer(x: Inner(a: 40, b: 50), y: 60))

	oraw := memcpy(omem.pointer(), omem.pointer().as_const(), 0)
	expect_true(oraw != null)?

	if oraw != null {
		optr Ptr[Outer] := oraw
		ocopied := optr.as_const().copy(2)
		expect_equal(ocopied[1].x.a, 40)?
		expect_equal(ocopied[1].x.b, 50)?
		expect_equal(ocopied[1].y, 60)?
	}

	// pointer_to / const_pointer_to round-trip through C memcpy with exact C layout.
	src_outer := Outer(x: Inner(a: 77, b: 8), y: 99)
	var dst_outer = Outer()
	void memcpy(pointer_to(dst_outer), const_pointer_to(src_outer), 12)
	expect_equal(dst_outer.x.a, 77)?
	expect_equal(dst_outer.x.b, 8)?
	expect_equal(dst_outer.y, 99)?

	src_packed := Packed(a: 9, b: 0x12345678)
	var dst_packed = Packed()
	void memcpy(pointer_to(dst_packed), const_pointer_to(src_packed), 5)
	expect_equal(dst_packed.a, 9)?
	expect_equal(dst_packed.b, 0x12345678)?

	// [N]Packed element writes and reads agree on stride and offsets.
	var arr Array[Packed, 2] = [Packed(a: 1, b: 2), Packed(a: 3, b: 4)]
	arr[1] = Packed(a: 5, b: 6)
	expect_equal(arr[0].a, 1)?
	expect_equal(arr[0].b, 2)?
	expect_equal(arr[1].a, 5)?
	expect_equal(arr[1].b, 6)?

	// var extern union normalizes Bool (2 != 0 -> true) and reads/writes Packed in C
	// layout.
	var u = U(i: 2)
	expect_true(u.b)?
	u.p = Packed(a: 7, b: 0x01020304)
	expect_equal(u.p.a, 7)?
	expect_equal(u.p.b, 0x01020304)?
}

fn loop_conv_add(n Int, offset UInt64) Int {
	var sum = 0

	for i in 0..n {
		u := i.to_uint64_wrapping() + offset
		s := u.to_int_wrapping()
		sum = sum ^ (s + 1)
	}

	return sum
}

test "loop versioning keeps signed overflow check after UInt64->Int conversion" {
	// Non-wrapping range completes cleanly.
	expect_equal(loop_conv_add(3, 10), 11 ^ 12 ^ 13)?

	// Crossing INT64_MAX must fault on s + 1 instead of silently wrapping to INT64_MIN.
	p := promise(() => ok(loop_conv_add(5, 9223372036854775805)))
	res := p.wait()
	expect_true(res.is_error())?
}

interface Getter {
	fn get() List[Int]
}

type BoomHolder {
	items List[Int]
}

fn hold BoomHolder.get() &List[Int] {
	panic("getter boom")
	return self.items
}

fn call_getter(g Getter) List[Int] {
	return g.get()
}

type BoomClose {
	id Int
}

fn move BoomClose.close() Void! {
	panic("close boom")
	return ok(void)
}

test "vtable, bound-method, and close-slot thunks guard undef returns during unwind" {
	p1 := promise(
		() => {
			h := BoomHolder(items: [1, 2, 3])
			return ok(call_getter(h).length())
		}
	)

	expect_true(p1.wait().is_error())?

	p2 := promise(
		() => {
			h := BoomHolder(items: [4, 5, 6])
			f := h.get
			return ok(f().length())
		}
	)

	expect_true(p2.wait().is_error())?

	p3 := promise(
		() => {
			c := BoomClose(id: 1)
			_ := c.id
			return ok(1)
		}
	)

	expect_true(p3.wait().is_error())?
}

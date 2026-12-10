// conform: tags=testing,tier-stdlib
// conform: phase=test
// ms: allow_effect ffi
import (
	CChar, CInt, Ptr, c_align, c_memory, c_size, pointer_to from "@std/c.ms",
	expect_equal from "@std/test/test.ms",
)

extern type SockAddrUn {
	sun_family UInt16
	sun_path Array[CChar, 108]
}

extern type SmallArr {
	vals Array[Int32, 4]
}

extern type NestedArr {
	mat Array[Array[Int16, 3], 2]
}

extern type Point2 {
	x, y Int32
}

extern type Poly2 {
	pts Array[Point2, 2]
}

extern fn memset(dst Ptr[Void], ch CInt, n UInt64) Ptr[Void]?

test "fixed array layout size and align" {
	expect_equal(c_size[SockAddrUn](), 110)?
	expect_equal(c_align[SockAddrUn](), 2)?
	expect_equal(c_size[SmallArr](), 16)?
	expect_equal(c_align[SmallArr](), 4)?
	expect_equal(c_size[NestedArr](), 12)?
	expect_equal(c_align[NestedArr](), 2)?
	expect_equal(c_size[Poly2](), 16)?
	expect_equal(c_align[Poly2](), 4)?
}

test "fixed array default zero init, indexing, length, and write" {
	var addr = SockAddrUn(sun_family: 1)
	expect_equal(addr.sun_family, 1)?
	expect_equal(addr.sun_path.length(), 108)?
	expect_equal(addr.sun_path[0], 0)?
	expect_equal(addr.sun_path[107], 0)?
	addr.sun_path[0] = 47
	addr.sun_path[1] = 116
	addr.sun_path[2] = 109
	addr.sun_path[3] = 112
	expect_equal(addr.sun_path[0], 47)?
	expect_equal(addr.sun_path[3], 112)?
}

test "fixed array literal init, nested arrays, and struct elements" {
	s := SmallArr(vals: [10, 20, 30, 40])
	expect_equal(s.vals.length(), 4)?
	expect_equal(s.vals[0], 10)?
	expect_equal(s.vals[3], 40)?

	var n = NestedArr()
	expect_equal(n.mat.length(), 2)?
	expect_equal(n.mat[0].length(), 3)?
	n.mat[1][2] = 77
	expect_equal(n.mat[1][2], 77)?

	var poly = Poly2(pts: [Point2(x: 1, y: 2), Point2(x: 3, y: 4)])
	expect_equal(poly.pts[0].x, 1)?
	expect_equal(poly.pts[1].y, 4)?
	poly.pts[0] = Point2(x: 9, y: 8)
	expect_equal(poly.pts[0].x, 9)?
}

test "fixed array round-trips through C pointer" {
	var s = SmallArr(vals: [1, 2, 3, 4])
	void memset(pointer_to(s), 0, 8)
	expect_equal(s.vals[0], 0)?
	expect_equal(s.vals[1], 0)?
	expect_equal(s.vals[2], 3)?
	expect_equal(s.vals[3], 4)?
	if mem := c_memory[SmallArr](1) {
		expect_equal(mem.get(0).vals[0], 0)?
	}
}

fn set_first(var s &SmallArr, v Int32) Void {
	s.vals[0] = v
}

test "fixed array compound assign, expression-bodied set, and pointer_to single-eval index" {
	var s = SmallArr(vals: [10, 20, 30, 40])
	set_first(s, 99)
	expect_equal(s.vals[0], 99)?
	s.vals[1] += 5
	expect_equal(s.vals[1], 25)?

	var calls = 0

	idx := () => {
		calls += 1
		return 2
	}

	void memset(pointer_to(s.vals[idx()]), 0, 4)
	expect_equal(calls, 1)?
	expect_equal(s.vals[2], 0)?
	expect_equal(s.vals[3], 40)?
}

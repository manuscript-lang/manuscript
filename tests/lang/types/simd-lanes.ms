// conform: tags=types,numbers,tier-core
// conform: phase=test
// conform: origin=Simd[T, N]: lane-wise arithmetic, masks, select, list load and store
import (
	SimdNumber from "@std/intrinsics.ms",
	expect_equal from "@std/test/test.ms",
)

fn doubled[T SimdNumber, N](v Simd[T, N]) Simd[T, N] {
	return v + v
}

test "lanes add, subtract and multiply and wrap at the lane width" {
	a := Simd[Int8, 4](fill: 100)
	b := Simd[Int8, 4](fill: 100)
	expect_equal(a.add(b).lane(0), -56)?
	expect_equal(a.subtract(b).lane(3), 0)?

	wide := Simd[Int16, 8](fill: 300)
	expect_equal(wide.multiply(wide).lane(7), 24464)?

	half := Simd[Float32, 4](fill: 1.5)
	expect_equal(half.multiply(Simd[Float32, 4](fill: 2.0)).lane(1), 3.0)?
}

test "min and max follow the lane signedness" {
	signed := Simd[Int16, 4](fill: -1)
	small := Simd[Int16, 4](fill: 5)
	expect_equal(signed.min(small).lane(0), -1)?
	expect_equal(signed.max(small).lane(0), 5)?

	high := Simd[UInt16, 4](fill: 65535)
	low := Simd[UInt16, 4](fill: 5)
	expect_equal(high.min(low).lane(2), 5)?
	expect_equal(high.max(low).lane(2), 65535)?
}

test "comparison masks drive select and any, all" {
	xs := [1, 5, 2, 8]
	ys := [4, 4, 4, 4]
	x Simd[Int, 4] := xs.load(0)
	y Simd[Int, 4] := ys.load(0)
	mask := x.less_lanes(y)
	picked := x.select(mask, y)
	expect_equal(picked.lane(0), 1)?
	expect_equal(picked.lane(1), 4)?
	expect_equal(picked.lane(2), 2)?
	expect_equal(picked.lane(3), 4)?
	expect_equal(mask.any(), true)?
	expect_equal(mask.all(), false)?
	expect_equal(x.equal_lanes(x).all(), true)?
	expect_equal(x.not_equal_lanes(x).any(), false)?
}

test "load and store move lanes between a list and a vector" {
	var xs = [1, 2, 3, 4, 5, 6, 7, 8]
	v Simd[Int, 4] := xs.load(2)
	xs.store(0, v.add(Simd[Int, 4](fill: 10)))
	expect_equal(xs, [13, 14, 15, 16, 5, 6, 7, 8])?
}

test "bit operations act on every lane" {
	a := Simd[UInt8, 4](fill: 0xF0)
	b := Simd[UInt8, 4](fill: 0x3C)
	expect_equal(a.bit_and(b).lane(0), 0x30)?
	expect_equal(a.bit_or(b).lane(1), 0xFC)?
	expect_equal(a.bit_xor(b).lane(2), 0xCC)?
	expect_equal(a.bit_not().lane(3), 0x0F)?
}

test "a vector copies and Bool masks reduce" {
	a := Simd[Int, 4](fill: 1)
	var copies List[Simd[Int, 4]] = [a, a]
	copies.append(a)
	expect_equal(copies.length(), 3)?

	flags := Simd[Bool, 4](fill: true)
	expect_equal(flags.any(), true)?
	expect_equal(flags.all(), true)?
}

test "operators work lane by lane" {
	a := Simd[Int16, 8](fill: 3)
	b := Simd[Int16, 8](fill: 4)
	expect_equal(((a + b) * b - a).lane(1), 25)?
	expect_equal((a < b).all(), true)?
	expect_equal((a == b).any(), false)?
	expect_equal((a != b).all(), true)?

	wrapped := Simd[UInt8, 4](fill: 200) + Simd[UInt8, 4](fill: 100)
	expect_equal(wrapped.lane(0), 44)?
	expect_equal(
		(wrapped & Simd[UInt8, 4](fill: 15) | Simd[UInt8, 4](fill: 64)).lane(3), 76
	)?
	expect_equal((Simd[Float, 4](fill: 1.5) / Simd[Float, 4](fill: 0.5)).lane(0), 3.0)?
}

test "unary operators negate and flip every lane" {
	a := Simd[Int16, 4](fill: 5)
	expect_equal((-a).lane(0), -5)?
	expect_equal((-Simd[Float32, 4](fill: 1.5)).lane(2), -1.5)?
	expect_equal((~Simd[UInt8, 4](fill: 15)).lane(0), 240)?
	expect_equal((not Simd[Bool, 4](fill: false)).all(), true)?
}

test "generic code over the lane type bounds it with a type set" {
	expect_equal(doubled(Simd[Int16, 4](fill: 21)).lane(0), 42)?
	expect_equal(doubled(Simd[Float, 2](fill: 1.25)).lane(1), 2.5)?
}

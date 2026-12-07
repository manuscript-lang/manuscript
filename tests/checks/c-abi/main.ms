// C structs passed to and returned from C by value, one per shape the C ABI classifies
// differently (shapes.c).
import Ptr from "@std/c.ms"

extern type Pair32 {
	quot, rem Int32
}

extern type Pair64 {
	a, b Int64
}

extern type Point {
	x, y Float
}

extern type Vec3 {
	x, y, z Float32
}

extern type Mixed {
	id Int64
	score Float
}

extern type Inner {
	word Int32
	tag Int8
}

extern type Nested {
	inner Inner
	last Int8
}

extern type Narrow {
	small Int8
	flag Bool
	half Int16
	full Int32
}

extern type IntFloat {
	n Int32
	f Float32
}

extern type Triple {
	a, b, c Int32
}

extern type Flat {
	x, y Float32
}

extern type Space {
	at Flat
	z Float32
}

extern type DoubleInt {
	d Float
	n Int32
}

extern type Tiny3 {
	a, b, c Int8
}

extern type Target

extern type Handle {
	p Ptr[Target]?
	n Int64
}

extern fn pair32_fold(value Pair32) Int64

extern fn pair32_make(quot, rem Int32) Pair32

extern fn pair64_fold(value Pair64) Int64

extern fn pair64_make(a, b Int64) Pair64

extern fn point_fold(value Point) Float

extern fn point_make(x, y Float) Point

extern fn vec3_fold(value Vec3) Float

extern fn vec3_make(x, y, z Float32) Vec3

extern fn mixed_fold(value Mixed) Float

extern fn mixed_make(id Int64, score Float) Mixed

extern fn nested_fold(value Nested) Int64

extern fn nested_make(word Int32, tag, last Int8) Nested

extern fn narrow_fold(value Narrow) Int64

extern fn narrow_make(small Int8, flag Bool, half Int16, full Int32) Narrow

extern fn late_pair(a, b, c, d, e, f, g Int64, value Pair64, h Int64) Int64

extern fn late_point(a, b, c, d, e, f, g Float, value Point, h Float) Float

extern fn late_space(a, b, c, d, e, f, g Float, value Space, h Float32) Float

extern fn squeeze_pair(a, b, c, d, e Int64, value Pair64, h Int64) Int64

extern fn int_float_fold(value IntFloat) Float

extern fn int_float_make(n Int32, f Float32) IntFloat

extern fn triple_fold(value Triple) Int64

extern fn triple_make(a, b, c Int32) Triple

extern fn space_fold(value Space) Float

extern fn space_make(x, y, z Float32) Space

extern fn double_int_fold(value DoubleInt) Float

extern fn double_int_make(d Float, n Int32) DoubleInt

extern fn tiny3_fold(value Tiny3) Int64

extern fn tiny3_make(a, b, c Int8) Tiny3

extern fn handle_make(n Int64) Handle

extern fn handle_fold(value Handle) Int64

extern fn signed_beside(value Pair64, x Int8, y Int16) Int64

extern type OneByte {
	a Int8
}

extern type OneShort {
	a Int16
}

extern type OneInt {
	a Int32
}

extern type OneFloat {
	x Float32
}

extern type OneDouble {
	x Float
}

extern type Vec4 {
	x, y, z, w Float32
}

extern type FloatDouble {
	a Float32
	b Float
}

extern type Int2Byte {
	a, b Int32
	c Int8
}

extern type FloatPair {
	a, b Float32
}

extern type ThreeShort {
	a, b, c Int16
}

extern type Bytes16 {
	b0, b1, b2, b3, b4, b5, b6, b7, b8, b9, b10, b11, b12, b13, b14, b15 Int8
}

extern fn one_byte_make(a Int8) OneByte

extern fn one_byte_fold(value OneByte) Int64

extern fn one_short_make(a Int16) OneShort

extern fn one_short_fold(value OneShort) Int64

extern fn one_int_make(a Int32) OneInt

extern fn one_int_fold(value OneInt) Int64

extern fn one_float_make(x Float32) OneFloat

extern fn one_float_fold(value OneFloat) Float

extern fn one_double_make(x Float) OneDouble

extern fn one_double_fold(value OneDouble) Float

extern fn vec4_make(x, y, z, w Float32) Vec4

extern fn vec4_fold(value Vec4) Float

extern fn late_vec4(a, b, c, d, e Float, value Vec4, tail Float32) Float

extern fn float_double_make(a Float32, b Float) FloatDouble

extern fn float_double_fold(value FloatDouble) Float

extern fn int2byte_make(a, b Int32, c Int8) Int2Byte

extern fn int2byte_fold(value Int2Byte) Int64

extern fn float_pair_make(a, b Float32) FloatPair

extern fn float_pair_fold(value FloatPair) Float

extern fn three_short_make(a, b, c Int16) ThreeShort

extern fn three_short_fold(value ThreeShort) Int64

extern fn bytes16_make(base Int8) Bytes16

extern fn bytes16_fold(value Bytes16) Int64

extern fn late_non_hfa(
	a0,
	a1,
	a2,
	a3,
	a4,
	a5,
	a6,
	a7 Int64,
	t3 Tiny3,
	ts ThreeShort,
	tr Triple,
	b16 Bytes16,
	c Int8,
	s Int16,
	n Int32,
	flag Bool,
) Int64

extern fn many_narrow(
	a0,
	a1,
	a2,
	a3,
	a4,
	a5,
	a6,
	a7 Int64,
	c Int8,
	uc UInt8,
	s Int16,
	us UInt16,
	n Int32,
	un UInt32,
	flag Bool,
	f Float32,
) Int64

extern fn bool_beside(value Pair32, flag Bool) Bool

extern fn signed_byte_ret(x Int8) Int8

fn main() Void {
	p := pair32_make(17, 5)
	print(f"pair32 {p.quot} {p.rem} {pair32_fold(Pair32(quot: 3, rem: 4))}")

	q := pair64_make(1000000000007, -2)
	print(f"pair64 {q.a} {q.b} {pair64_fold(q)}")

	t := point_make(1.5, -2.25)
	print(f"point {t.x} {t.y} {point_fold(t)}")

	v := vec3_make(1.5, 2.5, 3.5)
	print(f"vec3 {v.x} {v.y} {v.z} {vec3_fold(v)}")

	m := mixed_make(42, 0.5)
	print(f"mixed {m.id} {m.score} {mixed_fold(m)}")

	n := nested_make(9, -3, 7)
	print(f"nested {n.inner.word} {n.inner.tag} {n.last} {nested_fold(n)}")

	w := narrow_make(-5, true, -300, 70000)
	print(f"narrow {w.small} {w.flag} {w.half} {w.full} {narrow_fold(w)}")
	print(f"late {late_pair(1, 2, 3, 4, 5, 6, 7, Pair64(a: 8, b: 9), 10)}")
	print(
		f"late {late_point(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, Point(x: 8.0, y: 9.0), 10.0)}"
	)
	print(f"squeeze {squeeze_pair(1, 2, 3, 4, 5, Pair64(a: 8, b: 9), 10)}")

	i := int_float_make(-4, 0.25)
	print(f"int_float {i.n} {i.f} {int_float_fold(i)}")

	r := triple_make(1, -2, 3)
	print(f"triple {r.a} {r.b} {r.c} {triple_fold(r)}")

	s := space_make(1.0, 2.0, 3.5)
	print(f"space {s.at.x} {s.at.y} {s.z} {space_fold(s)}")
	print(
		f"late_space {late_space(1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, space_make(1.0, 2.0, 3.5), 0.5)}"
	)

	di := double_int_make(2.5, -7)
	print(f"double_int {di.d} {di.n} {double_int_fold(di)}")

	t3 := tiny3_make(1, -2, 3)
	print(f"tiny3 {t3.a} {t3.b} {t3.c} {tiny3_fold(t3)}")
	print(f"handle {handle_fold(handle_make(7))}")
	print(f"signed {signed_beside(Pair64(a: 2, b: 0), -5, -300)}")

	ob := one_byte_make(-7)
	os := one_short_make(-300)
	oi := one_int_make(-70000)
	of := one_float_make(1.25)
	od := one_double_make(-3.5)
	print(
		f"singles {one_byte_fold(ob)} {one_short_fold(os)} {one_int_fold(oi)} {one_float_fold(of)} {one_double_fold(od)}"
	)

	v4 := vec4_make(1.0, 2.0, 3.0, 4.5)
	print(
		f"vec4 {v4.x} {v4.y} {v4.z} {v4.w} {vec4_fold(v4)} {late_vec4(1.0, 2.0, 3.0, 4.0, 5.0, v4, 0.5)}"
	)

	fd := float_double_make(1.5, -2.25)
	print(f"float_double {fd.a} {fd.b} {float_double_fold(fd)}")

	i2b := int2byte_make(2, -3, 4)
	print(f"int2byte {i2b.a} {i2b.b} {i2b.c} {int2byte_fold(i2b)}")

	fp := float_pair_make(1.5, 2.25)
	print(f"float_pair {fp.a} {fp.b} {float_pair_fold(fp)}")

	ts := three_short_make(1, -2, 3)
	print(f"three_short {ts.a} {ts.b} {ts.c} {three_short_fold(ts)}")

	b16 := bytes16_make(-5)
	print(f"bytes16 {b16.b0} {b16.b15} {bytes16_fold(b16)}")
	print(
		f"late_non_hfa {late_non_hfa(1, 2, 3, 4, 5, 6, 7, 8, tiny3_make(1, -2, 3), three_short_make(1, -2, 3), triple_make(1, -2, 3), bytes16_make(-5), -4, -20, 700, true)}"
	)
	print(
		f"many_narrow {many_narrow(1, 2, 3, 4, 5, 6, 7, 8, -5, 250, -300, 60000, -1000, 70000, true, 1.5)}"
	)
	print(
		f"bool_signed {bool_beside(Pair32(quot: 3, rem: 4), true)} {bool_beside(Pair32(quot: 3, rem: 4), false)} {signed_byte_ret(5)}"
	)

	var loop_sum Int64 = 0

	for k in 0..1000 {
		void pair32_make(1, 2)
		loop_sum += tiny3_fold(tiny3_make(1, 0, (k % 5).to_int8() or 0))
	}

	print(f"loop {loop_sum}")

	mk := pair32_make
	fld := pair32_fold
	fv := mk(17, 5)
	print(f"fnval {fv.quot} {fv.rem} {fld(fv)}")
}

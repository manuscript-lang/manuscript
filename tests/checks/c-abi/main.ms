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
	p Ptr[Target]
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
}

// conform: tags=ownership
// conform: phase=run
// Reading fields (including indices >= 32) from a temporary record
// with more than 32 fields releases every remaining field cleanly without tripping a
// 32-field mask limit.

type Wide {
	f0, f1, f2, f3, f4, f5, f6, f7, f8, f9, f10, f11, f12, f13, f14, f15, f16, f17 String
	sep Int
	f18, f19, f20, f21, f22, f23, f24, f25, f26, f27, f28, f29, f30, f31, f32, f33, f34, f35 String
}

fn s(tag &String, n Int) String => f"{tag}-{n}"

fn make_wide(tag &String) Wide {
	return Wide(
		s(tag, 0),
		s(tag, 1),
		s(tag, 2),
		s(tag, 3),
		s(tag, 4),
		s(tag, 5),
		s(tag, 6),
		s(tag, 7),
		s(tag, 8),
		s(tag, 9),
		s(tag, 10),
		s(tag, 11),
		s(tag, 12),
		s(tag, 13),
		s(tag, 14),
		s(tag, 15),
		s(tag, 16),
		s(tag, 17),
		0,
		s(tag, 18),
		s(tag, 19),
		s(tag, 20),
		s(tag, 21),
		s(tag, 22),
		s(tag, 23),
		s(tag, 24),
		s(tag, 25),
		s(tag, 26),
		s(tag, 27),
		s(tag, 28),
		s(tag, 29),
		s(tag, 30),
		s(tag, 31),
		s(tag, 32),
		s(tag, 33),
		s(tag, 34),
		s(tag, 35),
	)
}

fn main() Void {
	low := make_wide("a").f2
	high := make_wide("b").f34
	c := make_wide("c")
	f1 := c.f1
	f33 := c.f33
	f35 := c.f35
	w := make_wide("d")
	last := w.f35
	print(low)
	print(high)
	print(f"{f1},{f33},{f35}")
	print(last)
}
// expect-exit: 0
// expect-stdout: a-2
// expect-stdout: b-34
// expect-stdout: c-1,c-33,c-35
// expect-stdout: d-35

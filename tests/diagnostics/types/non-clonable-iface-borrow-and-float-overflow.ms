// conform: tags=interfaces,numbers,tier-core
// conform: phase=check
// Regression tests for:
// 1. Interface satisfaction rejecting `&T` -> owned `T` when `T` is non-Clonable.
// 2. Overflowing float literals with `_` separators or length >= 128.

type Res {
	fd Int
}

fn move Res.close() Void! {
	return ok()
}

type ResBox {
	r Res
}

fn hold ResBox.get() &Res {
	return self.r
}

interface ResGetter {
	fn get() Res
}

fn take_res(g ResGetter) Void {
	r := g.get()
	void r
}

type View {
	s &String
}

type ViewBox {
	v View
}

fn hold ViewBox.get() &View {
	return self.v
}

interface ViewGetter {
	fn get() View
}

fn take_view(g ViewGetter) Void {
	v := g.get()
	void v
}

fn test_non_clonable_iface() Void {
	rb := ResBox(r: Res(fd: 7))
	take_res(rb)
	s := "hello"
	vb := ViewBox(v: View(s: s))
	take_view(vb)
}

fn test_float_overflow() Void {
	a := 1_000.0e400
	b Float32 := 1_000.0e40
	c := 1000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000.0e400
	void a
	void b
	void c
}
// expect-error: MS3001 55:14 expected ResGetter, found ResBox (in argument 'g' of take_res); ResBox does not satisfy ResGetter (get returns a `&` borrow, which cannot be cloned into the interface's non-Clonable owned result)
// expect-error: MS3001 58:15 expected ViewGetter, found ViewBox (in argument 'g' of take_view); ViewBox does not satisfy ViewGetter (get returns a `&` borrow, which cannot be cloned into the interface's non-Clonable owned result)
// expect-error: MS3070 62:10 Float literal is outside finite binary64 range; use a smaller magnitude (about 1.8e308 at most)
// expect-error: MS3070 63:18 Float literal is outside finite binary32 range; use a smaller magnitude (about 3.4e38 at most)
// expect-error: MS3070 64:10 Float literal is outside finite binary64 range; use a smaller magnitude (about 1.8e308 at most)

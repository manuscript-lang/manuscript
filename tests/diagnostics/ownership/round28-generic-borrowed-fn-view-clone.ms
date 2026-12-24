// conform: tags=ownership,generics,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed function field out of a generic look-record `View[T]`
// instantiated with a function type must be rejected.
type View[T] {
	item &T
}

fn dup_view[T Clonable](v View[T]) T {
	return v.item.clone()
}

fn make_dangling(f fn() Int) fn() Int {
	v := View[fn() Int](item: f)
	return dup_view[fn() Int](v)
}

fn main() Void {
	var x = 42

	f := () => {
		x += 1
		return x
	}

	g := make_dangling(f)
	void f()
	void g()
}

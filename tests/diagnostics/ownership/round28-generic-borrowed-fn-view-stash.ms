// conform: tags=ownership,generics,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed function field out of a generic look-record `View[T]`
// into an owned sink must be rejected when `T` is a function type.
type View[T] {
	item &T
}

fn stash_view[T Clonable](var out &List[T], v View[T]) Void {
	out.append(v.item.clone())
}

fn make_dangling(f fn() Int) fn() Int {
	var fs List[fn() Int] = []
	v := View[fn() Int](item: f)
	stash_view[fn() Int](fs, v)
	return fs[0].clone()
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

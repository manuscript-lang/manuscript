// conform: tags=ownership,generics,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed generic `&T` instantiated with a function type and
// returning the clone must be rejected, because the caller may pass a scoped
// closure capturing stack addresses.
fn dup[T Clonable](x &T) T {
	return x.clone()
}

fn make_dangling() fn() Int {
	var x = 42

	f := () => {
		x += 1
		return x
	}

	g := dup(f)
	void f()
	return g
}

fn main() Void {
	g := make_dangling()
	void g()
}

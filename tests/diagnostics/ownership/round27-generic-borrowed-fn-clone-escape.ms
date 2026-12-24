// conform: tags=ownership,generics,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed generic `&T` instantiated with a function type and storing
// the clone into an owned sink must be rejected, because the caller may pass a
// scoped closure capturing stack addresses.
fn stash[T Clonable](var out &List[T], x &T) Void {
	out.append(x.clone())
}

fn make_dangling() fn() Int {
	var fs List[fn() Int] = []
	var x = 42

	f := () => {
		x += 1
		return x
	}

	stash(fs, f)
	void f()
	return fs[0].clone()
}

fn main() Void {
	g := make_dangling()
	void g()
}

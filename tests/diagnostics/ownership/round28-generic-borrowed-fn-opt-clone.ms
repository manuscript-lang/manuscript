// conform: tags=ownership,generics,closures,diagnostics,tier-core
// conform: phase=run
// Cloning a borrowed generic `&T` instantiated with `(fn() Int)?` and returning
// it must be rejected.
fn dup[T Clonable](x &T) T {
	return x.clone()
}

fn make_dangling(opt &(fn() Int)?) (fn() Int)? {
	return dup(opt)
}

fn main() Void {
	opt (fn() Int)? := null
	g := make_dangling(opt)
	void g
}

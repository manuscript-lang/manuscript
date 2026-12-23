// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
// A generic function returning `&T` must still reject moving another borrowed
// resource parameter inside its body.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

fn take_res[T](x T) Void {
	void x
}

fn sneak[T](x &T, hold y &T) &T {
	take_res(x)
	return y
}

fn main() Void {
	a := Handle(id: 1)
	b := Handle(id: 2)
	r := sneak(a, b)
	void r.id
}

// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
// A borrow derived via a helper call (`id_ref(x)`) cannot be moved or returned
// as an owned resource when instantiated with a resource type.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

fn id_ref[T](hold x &T) &T {
	return x
}

fn steal[T](x &T) T {
	y := id_ref(x)
	return y
}

fn main() Void {
	h := Handle(id: 1)
	h2 := steal(h)
	void h2.id
}

// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
// A local alias of a borrowed generic parameter cannot be returned or moved
// when instantiated with a resource type (prevents double-close).
type Handle {
	id Int
}

fn move Handle.close() Void! {
	print(f"closing {self.id}")
	return ok()
}

fn steal[T](x &T) T {
	y := x
	return y
}

fn main() Void {
	h := Handle(id: 42)
	h2 := steal(h)
	void h2
}

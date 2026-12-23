// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
// Assigning a borrowed generic parameter into a `var` owned sink cannot move
// a resource out of a borrow when instantiated with a resource type.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

fn overwrite[T](var out &T, x &T) Void {
	out = x
}

fn main() Void {
	var a = Handle(id: 1)
	b := Handle(id: 2)
	overwrite(a, b)
	void a.id
}

// conform: tags=ownership,generics,diagnostics,tier-core
// conform: phase=run
// Capturing a borrowed generic parameter in an escaping closure cannot move
// a resource out of a borrow when instantiated with a resource type.
type Handle {
	id Int
}

fn move Handle.close() Void! {
	return ok()
}

fn take_res[T](x T) Void {
	void x
}

fn capture_move[T](x &T) Void {
	g := () => take_res(x)
	g()
}

fn main() Void {
	h := Handle(id: 1)
	capture_move(h)
}

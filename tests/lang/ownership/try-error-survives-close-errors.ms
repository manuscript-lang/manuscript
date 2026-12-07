// conform: tags=ownership,tier-core
// conform: phase=run
type Resource {
	id Int
	closed Bool = false
}

fn move Resource.close() Void! {
	if not self.closed {
		self.closed = true
		print(f"close {self.id}")
		return error(Error(f"close {self.id}", kind: "ECLOSE"))
	}
}

fn failure() Int! {
	return error(Error("try error", kind: "ETRY"))
}

// `?` leaves the function with the try error; the resources' close errors do not
// replace it, and both resources still close, last declared first.
fn propagated() Int! {
	_first := Resource(1)
	_second := Resource(2)
	return ok(failure()?)
}

fn main() Void {
	result := propagated()
	if result.is_error() { print(result.err().message) }
}

// conform: tags=ownership,tier-core
// conform: phase=run
type Resource {
	id Int
}

fn move Resource.close() Void! {
	print(f"close {self.id}")
}

type Pair {
	first, second Resource
}

// The old field closes first, then the live fields close, last declared first, whether
// the function returns a scalar read from the record or nothing.
fn replaces_field() Int {
	var pair = Pair(Resource(1), Resource(2))
	pair.first = Resource(3)
	print("replaced")
	return pair.first.id
}

fn main() Void {
	print(replaces_field())
}

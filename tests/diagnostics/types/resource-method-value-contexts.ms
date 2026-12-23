// conform: tags=ownership,diagnostics,tier-core
// conform: phase=check
// Consuming resource methods cannot be used as function values in any
// expression context (call arguments, typed bindings, etc.).
type Handle {
	id Int
}

fn move Handle.close() Void! {
	void self.id
	return ok()
}

fn run_twice(f fn() Void!) Void {
	void f()
	void f()
}

fn main() Void {
	h1 := Handle(id: 1)
	run_twice(h1.close)

	h2 := Handle(id: 2)
	f fn() Void! := h2.close
	void f()
}

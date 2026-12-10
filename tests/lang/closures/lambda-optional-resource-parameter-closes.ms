// conform: tags=closures,scope-cleanup,tier-core
// conform: phase=run
// A lambda parameter written `v Marker?` takes its argument: the lambda closes it when
// it returns, as a named function does, although the parameter is lifted to carry its
// implied `null` default.
import Closeable, print from "@std/core.ms"

type Marker {
	id Int
	open Bool
}

fn move Marker.close() Void! {
	if self.open {
		self.open = false
		print(f"closed-{self.id}")
	}
}

fn mk(id Int) Marker? {
	print(f"made-{id}")
	return Marker(id, true)
}

fn see(x &Marker?) Void {
	return
}

fn take(v Marker?) Void {
	see(v)
}

fn mk2(id Int) Marker {
	print(f"made-{id}")
	return Marker(id, true)
}

fn main() Void! {
	take(mk(1))

	f := fn(v Marker) Void { print("body") }
	f(mk2(2))

	h := fn(v Marker?) Void { print("body") }
	h(mk(3))
}

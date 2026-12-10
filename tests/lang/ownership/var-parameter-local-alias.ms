// conform: tags=ownership,scope-cleanup,tier-core
// conform: phase=run
// A `var` parameter is borrowed, so a local name for it does not take it from the
// caller: the caller still owns the resource and closes it once.
type Gate {
	name String
}

fn move Gate.close() Void! {
	print(f"close {self.name}")
}

fn peek(var gate &Gate) UInt {
	other := gate
	return other.name.length()
}

fn main() Void! {
	var g = Gate(name: "a".clone())
	print(peek(g))
	print(g.name)
	g.close()?
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: a
// expect-stdout: close a

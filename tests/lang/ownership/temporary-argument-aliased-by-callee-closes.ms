// conform: tags=ownership,tier-core
// conform: phase=run
// A temporary passed to a call closes at the end of the statement whatever the callee's body does with the
// parameter: a `var` parameter rebound to a local still leaves the caller's temporary to close.
type Gate {
	name String
}

fn move Gate.close() Void! {
	print(f"close {self.name}")
}

fn open(n &String) Gate {
	return Gate(name: n.clone())
}

fn peek(var gate &Gate) UInt {
	other := gate
	return other.name.length()
}

fn main() Void {
	print(peek(open("a")))
	print("end")
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: close a
// expect-stdout: end

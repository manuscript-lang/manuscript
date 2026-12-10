// conform: tags=ownership,tier-core
// conform: phase=run
// `var x = r.get()` at the last use of `r` takes the value out of `r`: `x` owns it, so it
// is closed once, by `x`. While `r` is still used afterwards, `x` names the part of
// `r`.
type Conn {
	name String
	n Int
}

fn var Conn.bump() Void {
	self.n += 1
}

fn move Conn.close() Void! {
	print(f"close {self.n}")
	return ok()
}

fn make() Conn! => ok(Conn(name: "a long enough name for the heap", n: 1))

export fn main() Void {
	var accepted = make()
	if accepted.is_error() { return }

	var connection = accepted.get()
	connection.bump()
	void connection.close()
}
// expect-exit: 0
// expect-stdout: close 2

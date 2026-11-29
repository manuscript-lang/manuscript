import (
	given,
	prove,
	require,
) from "@std/test/verify.ms"

type Counter {
	n Int
}

fn Counter.invariant() Bool {
	return self.n >= 0
}

fn Counter.transition(next Counter) Bool {
	return next.n >= self.n
}

fn var Counter.inc(delta Int) Void {
	require(delta >= 0)
	self.n += delta
}

// ms: effect audit.log
// ms: allow_effect std.console.write
fn emit(msg String) Void {
	print(msg)
}

verify "counter monotonic" {
	var c = given[Counter]()
	d := given[Int]()
	require(d >= 0)
	before := c.n
	c.inc(d)
	prove(c.n >= before)
}

fn main() Void {
	emit("ok")
}

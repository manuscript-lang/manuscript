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

verify "compound assignment, strings, and integer bounds" {
	x := given[Int]()
	var y = x
	y += 1
	prove(y == x + 1)

	prove("a" + "b" == "ab")
	prove("aaa" < "zzz")

	u := given[UInt8]()
	prove(u >= 0 and u <= 255)
}

fn main() Void {
	return
}

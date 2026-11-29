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

fn var Counter.dec() Void {
	self.n -= 1
}

fn loopy(n Int) Int {
	var i = 0
	while i < n {
		i += 1
	}
	return i
}

verify "vacuous assumptions" {
	x := given[Int]()
	require(x > 10 and x < 5)
	prove(x == 0)
}

verify "compound and string counterexamples" {
	var c = given[Counter]()
	c.n -= 1
	prove(c.n == 1)

	s := given[String]()
	prove(s + "x" == s)
	prove("a" + "b" == "b")
	prove("zzz" < "aaa")
}

verify "unsupported constructs fail loudly" {
	prove(loopy(3) == 99)
	prove(1.5 > 2.0)
	xs := [1, 2]
	prove(xs.length() == 7)
}

fn main() Void {
	return
}

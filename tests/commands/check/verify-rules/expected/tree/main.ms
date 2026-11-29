import (
	given,
	prove,
	require,
) from "@std/test/verify.ms"

type Counter {
	n Int
}

fn Counter.invariant() Bool {
	print("impure")
	return self.n >= 0
}

fn Counter.transition(next Counter) Bool {
	return next.n >= self.n
}

fn bad_uses(x Int) Int {
	a := given[Int]()
	y := x + 1
	require(y > 0)
	prove(a >= 0)
	var c = Counter(n: 1)
	c.n = 2
	return y + c.n
}

verify "bad given type" {
	fn_val := given[fn() Int]()
	prove(fn_val() >= 0)
}

fn main() Void {
	print(bad_uses(1))
}

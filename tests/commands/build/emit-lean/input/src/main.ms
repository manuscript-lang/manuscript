import given, require, prove from "@std/test/verify.ms"

fn clamp(x, lo, hi Int) Int {
	if x < lo {
		return lo
	}
	if x > hi {
		return hi
	}
	return x
}

verify "clamp stays in bounds" {
	x := given[Int]()
	lo := given[Int]()
	hi := given[Int]()
	require(lo <= hi)
	r := clamp(x, lo, hi)
	prove(r >= lo and r <= hi)
}

fn main() Void {
	return
}

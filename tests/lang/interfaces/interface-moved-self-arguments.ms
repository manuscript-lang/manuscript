// conform: tags=interfaces,tier-core
// conform: phase=run
// An interface operation that takes interface values by value moves their payloads into the method, and
// frees nothing twice or not at all when an argument turns out to be another type (leak-check counts blocks).
interface Shape {
	fn both(a, b Shape) Bool
}

type Sq { s String }

type Ci { r String }

fn Sq.both(a, b Sq) Bool { return a.s == b.s }

fn Ci.both(a, b Ci) Bool { return true }

fn mk(n Int) Shape {
	if n == 0 { return Sq(s: "aa") }
	return Ci(r: "c")
}

fn main() Void {
	print(mk(0).both(mk(0), mk(0)))
	print(mk(0).both(mk(0), mk(1)))
	print(mk(0).both(mk(1), mk(0)))
	print(mk(1).both(mk(1), mk(0)))
}

import given, prove, require from "@std/test/verify.ms"

interface Val {
	fn get() Int
}

type Box {
	n Int
}

fn Box.get() Int {
	return self.n
}

fn read_val(v Val) Int {
	return v.get()
}

type Inner {
	x Int
}

fn var Inner.inc() Void {
	require(self.x < 100)
	self.x += 1
}

type Outer {
	inner Inner
}

type Counter {
	n Int
}

fn Counter.invariant() Bool {
	return self.n >= 0 and self.n <= 1000000
}

fn Counter.transition(next Counter) Bool {
	return next.n >= self.n
}

fn make_counter(init Int) Counter? {
	if init < 0 or init > 1000000 {
		return null
	}
	return Counter(n: init)
}

fn var Counter.add_counter(other Counter) Void {
	require(self.n + other.n <= 1000000)
	self.n += other.n
}

fn search_break(n, target Int) Int {
	require(n >= 0 and n <= 1000)

	var found = -1

	for i in 0..n {
		if i == target {
			found = i
			break
		}
	}

	return found
}

verify "option range, collections, and bitwise mask" {
	opt := given[UInt8?]()
	if opt != null {
		prove(opt.to_int() <= 255)
	}

	var s = given[Set[Int]]()
	var m = given[Map[Int, UInt8]]()
	k := given[Int]()

	if s.contains(k) {
		n := s.length()
		s.remove(k)
		prove(s.length() == n - 1)
	}

	if m.contains(k) {
		n := m.length()
		m.remove(k)
		prove(m.length() == n - 1)
	}

	u := given[UInt]()
	prove((u & 255) <= 255)
}

verify "list element fields, interface dispatch, nested mut, and laws" {
	var xs = given[List[Box]]()
	require(xs.length() > 0)
	xs[0].n = 7
	prove(read_val(xs[0]) == 7)

	var o = Outer(inner: Inner(x: 5))
	o.inner.inc()
	prove(o.inner.x == 6)

	c := given[Counter]()
	prove(c.n >= 0)
}

verify "counted loop with break" {
	n := given[Int]()
	t := given[Int]()
	require(n >= 0 and n <= 100)
	prove(search_break(n, t) >= -1)
}

fn main() Void {
	return
}

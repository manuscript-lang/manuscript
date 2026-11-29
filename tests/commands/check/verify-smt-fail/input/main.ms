import given, prove, require from "@std/test/verify.ms"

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
	prove("é" == "ü")
	prove("\n" == "\t")
}

verify "overflow" {
	n := given[UInt8]()
	m := n + 10
	prove(m >= 10)
	k := given[Int]()
	prove(k.abs() >= 0)
}

verify "loops, floats, lists, constructors, and division refutations" {
	prove(loopy(3) == 99)
	prove(1.5 > 2.0)

	xs := [1, 2]
	prove(xs.length() == 7)

	bad := Counter(n: -1)
	prove(bad.n == -1)

	a := given[Int]()
	b := given[Int]()
	q := a / b
	prove(q == q)

	var total = 0
	for i in 0..20 {
		total += 1
	}
	prove(total == 20)
}

verify "map insertion order refutation" {
	var m = {"a": 1}
	m["b"] = 2

	ks := m.keys()
	prove(ks[0] == "b")
}

fn main() Void {
	return
}

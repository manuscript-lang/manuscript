// conform: tags=lists,mutation,tier-stdlib
// conform: phase=run

type Counter {
	n UInt
}

fn var Counter.next() UInt {
	self.n += 1
	return self.n
}

fn main() Void {
	var c = Counter(0)
	var xs = ["a", "b", "c", "d", "e", "f", "g"]
	one := xs[c.next()].clone()
	two := xs[c.next()].clone()
	len := xs[c.next()].length()
	xs[c.next()] = "z"
	print(f"{one} {two} {len} {xs} {c.n}")
}
// expect-exit: 0
// expect-stdout: b c 1 [a, b, c, d, z, f, g] 4

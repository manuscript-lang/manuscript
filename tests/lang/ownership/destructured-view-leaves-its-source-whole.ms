// conform: tags=ownership,records,tier-core
// conform: phase=run
// Destructuring a local that views a list element reads the parts in place; the list
// keeps them.
type Pair {
	a, b String
}

fn di() Int {
	xs := [Pair("first".repeat(10), "second".repeat(10))]
	p := xs[0]
	{a, b} := p
	q := xs.first() or Pair("z", "z")
	{a: c} := q
	return a.length() + b.length() + c.length() + xs[0].a.length()
}

fn main() Void {
	print(di())
	print(di())
}
// expect-exit: 0
// expect-stdout: 210
// expect-stdout: 210

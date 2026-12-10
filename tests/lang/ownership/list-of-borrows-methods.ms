// conform: tags=ownership,lists,maps,stdlib,tier-core
// conform: phase=run
// conform: origin=design/proposals/stored-borrows-are-pointers.md
// `List[&T]` reads like a `List[T]`. What builds a new list keeps the same borrows, and
// `clone()` is the deep copy that owns its values.
type Big {
	name String
	size Int
}

fn Big.compare(other &Big) Int {
	return self.size.compare(other.size)
}

fn total(sizes &List[Int]) Int {
	return sizes.sum()
}

fn main() Void {
	var m = Map[String, Big]()
	m["c"] = Big("c", 30)
	m["a"] = Big("a", 10)
	m["b"] = Big("b", 20)

	keys := m.keys()
	vals := m.values()
	print(keys)
	print(keys.sorted())
	print(keys.contains("b"))
	print(keys.join(","))
	print(vals.length())
	print(vals.sorted()[0].name)
	print(vals.sorted((x, y) => y.size.compare(x.size))[0].name)
	print(vals.filter(big => big.size > 15).length())
	print(vals.map(big => big.size).sum())
	print(vals == m.values())

	var both List[&Big] = []
	both.extend(vals)
	both.extend(vals.filter(big => big.size == 10))
	print(both.length())

	var sizes = Map[String, Int]()
	sizes["x"] = 4
	sizes["y"] = 6
	print(sizes.values().sum())
	print(total(sizes.values().clone()))

	var owned = m.values().clone()
	owned[0].size = 99
	print(m["c"].size)
	print(owned[0].size)

	// A nullable borrow reads like a nullable value: `or` takes a plain default.
	fallback := Big("fallback", 0)
	print((vals.first() or fallback).name)

	var none List[&Big] = []
	print((none.first() or fallback).name)
	print((none.first() or Big("fresh", 1)).name)
}
// expect-exit: 0
// expect-stdout: [c, a, b]
// expect-stdout: [a, b, c]
// expect-stdout: true
// expect-stdout: c,a,b
// expect-stdout: 3
// expect-stdout: a
// expect-stdout: c
// expect-stdout: 2
// expect-stdout: 60
// expect-stdout: true
// expect-stdout: 4
// expect-stdout: 10
// expect-stdout: 10
// expect-stdout: 30
// expect-stdout: 99
// expect-stdout: c
// expect-stdout: fallback
// expect-stdout: fresh

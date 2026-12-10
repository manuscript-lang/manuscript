// conform: tags=ownership,tier-core
// conform: phase=run
// `keys()` and `values()` give a list of borrowed entries; the list itself can grow.
export fn main() Void {
	var m = {"a": 1, "b": 2}
	ks := m.keys()
	print(ks.length())
	for k in m.keys() {
		print(k)
	}

	var mine = m.keys()
	mine.append("c")
	print(mine)
	print(m.values())

	total := m.values().sum()
	print(total)
}
// expect-exit: 0
// expect-stdout: 2
// expect-stdout: a
// expect-stdout: b
// expect-stdout: [a, b, c]
// expect-stdout: [1, 2]
// expect-stdout: 3

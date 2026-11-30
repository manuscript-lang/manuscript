// conform: tags=destructuring,ownership,records,tier-core
// conform: phase=run
// `{a: s, b: xs} := p` of a plain local takes both fields out of `p`: `p` is released then, and its fields are freed once.
type Pair {
	a String
	b List[Int]
}

fn make() Pair {
	return Pair(a: f"y{2}", b: [3])
}

fn main() Void {
	p := make()
	{a: s, b: xs} := p
	print(s + f"{xs.length()}")
	q := make()
	{b: ys} := q
	print(ys.length())
}
// expect-exit: 0
// expect-stdout: y21
// expect-stdout: 1

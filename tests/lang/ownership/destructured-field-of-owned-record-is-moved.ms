// conform: tags=tier-core
// conform: phase=run
// A destructured field of a record the function owns moves out, so it can be rebound and changed without a copy.
type Pair {
	a String
	b String
}

fn take(move p Pair) String {
	{a} := p
	var keep = a
	keep = keep + "!"
	return keep
}

fn mk() String {
	q := Pair("x".clone(), "y".clone())
	{a} := q
	var keep = a
	keep = keep + "?"
	return keep
}

fn main() Int {
	print(take(Pair("m".clone(), "n".clone())))
	print(mk())
	return 0
}
// expect-exit: 0
// expect-stdout: m!
// expect-stdout: x?

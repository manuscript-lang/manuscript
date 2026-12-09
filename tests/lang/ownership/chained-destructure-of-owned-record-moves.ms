// conform: tags=tier-core
// conform: phase=run
// Destructuring a field out of a destructured field of an owned record moves it, so it can be rebound and changed without a copy.
type Pair {
	a String
	b String
}

type Outer {
	pair Pair
	tag String
}

fn take(move o Outer) String {
	{pair} := o
	{a} := pair
	var keep = a
	keep = keep + "!"
	return keep
}

fn main() Int {
	print(take(Outer(Pair("m".clone(), "n".clone()), "t".clone())))
	return 0
}
// expect-exit: 0
// expect-stdout: m!

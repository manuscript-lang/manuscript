// conform: tags=ownership,closures,tier-core
// conform: phase=check
// A closure's result is a new value: a part of a value it captures needs `.clone()`.
type Q {
	items List[String]
	name String
}

fn first(q &Q) String {
	f := () => q.items[0]
	return f()
}

fn named(q &Q) String {
	f := fn() String { return q.name }
	return f()
}

fn copied(q &Q) String {
	f := () => q.items[0].clone()
	return f()
}
// expect-error: MS3000 10:10 the closure's result is a part of a value it captures, but a closure returns a new value; build one from the part, or use the part in place without returning it
// expect-error: MS3000 15:10 the closure's result is a part of a value it captures, but a closure returns a new value; build one from the part, or use the part in place without returning it

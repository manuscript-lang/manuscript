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
// expect-error: MS3000 10:16 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`
// expect-error: MS3000 15:24 cannot return a borrowed value; call `.clone()` to return an owned copy, or mark the source parameter `hold`

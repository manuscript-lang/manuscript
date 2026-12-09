// conform: tags=testing,tier-core,closures
// conform: phase=check
// A returned closure that keeps a borrowed parameter would need a copy no `.clone()`
// asked for, so the checker rejects it: take the parameter with `move`, or capture a
// `.clone()`.
type Big {
	name String
	items List[Int]
}

fn size_reader(big Big) fn() UInt {
	return () => big.items.length()
}

export fn main() UInt {
	read := size_reader(Big("a name that is long enough to live on the heap", [1, 2]))
	return read()
}
// expect-error: MS3000 12:12 this closure outlives the statement but captures `big`, which is borrowed, not owned; keep the closure local so it borrows, or take the parameter by `move`; bind `own := big.clone()` only as a last resort

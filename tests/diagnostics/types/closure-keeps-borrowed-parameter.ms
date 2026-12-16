// conform: tags=testing,tier-core,closures
// conform: phase=check
// A returned closure that keeps a borrowed parameter would need a copy no `.clone()`
// asked for, so the checker rejects it: take the parameter with `move`, or capture a
// `.clone()`.
type Big {
	name String
	items List[Int]
}

fn size_reader(big &Big) fn() UInt {
	return () => big.items.length()
}

export fn main() UInt {
	read := size_reader(Big("a name that is long enough to live on the heap", [1, 2]))
	return read()
}
// expect-error: MS3000 15:8 entry must declare fn main; main returns UInt64, so return Void, Void! (an error prints and exits 1), Int?!, or an Int exit status

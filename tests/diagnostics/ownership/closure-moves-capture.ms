// conform: tags=diagnostics,ownership
// conform: phase=check
type Job {
	name String
}

fn work(move j Job) UInt {
	return j.name.length()
}

fn make() fn() UInt {
	copy := Job("abc")
	return () => work(copy)
}
// expect-error: MS3000 13:23 `copy` is moved here but used again when the closure at 13:12 that captures it runs again; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `copy.clone()` only if a second owner is truly needed

// conform: tags=diagnostics,ownership
// conform: phase=check
type Job {
	name String
}

fn work(move j Job) Int {
	return j.name.length()
}

fn make() fn() Int {
	copy := Job("abc")
	return () => work(copy)
}
// expect-error: MS3000 13:23 `copy` is moved here but used again when the closure at 13:12 that captures it runs again; a value has one owner, so move it only at its last use, or pass `copy.clone()` if the original is still needed

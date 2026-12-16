// conform: tags=diagnostics,ownership
// conform: phase=check
type Job {
	name String
}

fn work(j Job) UInt {
	return j.name.length()
}

fn make() fn() UInt {
	copy := Job("abc")
	return () => work(copy)
}
// expect-error: MS3000 13:18 cannot move borrowed value `copy` into a new owner; call `.clone()` to copy it, or mark the parameter `move`

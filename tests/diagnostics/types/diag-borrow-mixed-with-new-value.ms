// conform: tags=diagnostics,mutation,strings,tier-core
// conform: phase=check
// conform: origin=design/proposals/reference-ownership.md
type User {
	name String
}

fn display(hold u &User, anonymous Bool) String {
	if anonymous { return "anonymous" }
	return u.name
}

fn keep(u &User) List[String] {
	return [display(u, false)]
}
// expect-error: MS3000 10:5 function returns a borrow of a `hold` parameter but the return type is owned; write `&` on the return type or `.clone()`

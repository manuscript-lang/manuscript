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
// expect-error: MS3000 10:5 cannot return a borrowed value; return `.clone()`, or mark the source parameter `hold` and return `&`

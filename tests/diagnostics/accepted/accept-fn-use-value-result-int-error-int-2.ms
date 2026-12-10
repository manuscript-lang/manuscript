// conform: tags=diagnostics
// conform: phase=check
fn use(value &Int!) Int {
	match value {
		ok(n) => return n
		error(_) => return 0
	}
}
// expect-exit: 0

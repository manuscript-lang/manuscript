// conform: tags=diagnostics
// conform: phase=check
fn use(value &Int!) Int {
	return match value {
		ok(n) => n
		error(_) => 0
	}
}
// expect-exit: 0

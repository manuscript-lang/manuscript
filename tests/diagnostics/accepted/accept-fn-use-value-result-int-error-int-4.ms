// conform: tags=diagnostics
// conform: phase=check
fn use(value &Int!) Int {
	return value.get_or(0)
}
// expect-exit: 0

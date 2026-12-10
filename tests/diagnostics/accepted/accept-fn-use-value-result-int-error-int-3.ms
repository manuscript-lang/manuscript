// conform: tags=diagnostics
// conform: phase=check
fn use(value &Int!) Int {
	if n := value {
		return n
	}
	return 0
}
// expect-exit: 0

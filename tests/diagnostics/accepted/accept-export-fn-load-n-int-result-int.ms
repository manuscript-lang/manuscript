// conform: tags=diagnostics
// conform: phase=check
export fn load(n Int) Int! {
	return ok(n)
}
// expect-exit: 0

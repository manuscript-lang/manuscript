// conform: tags=diagnostics
// conform: phase=check
fn g(v Int) Int {
	return v
}

fn f() Int {
	x := 1
	return g(v: x.foo())
}
// expect-error: MS2001 9:19 unknown or ambiguous member foo on Int; run 'ms search Int' to see its members

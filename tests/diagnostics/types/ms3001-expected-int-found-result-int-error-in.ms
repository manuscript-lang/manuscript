// conform: tags=diagnostics
// conform: phase=check
fn p() Int! {
	return ok(1)
}

fn f() Int {
	return p()
}
// expect-error: MS3001 8:12 expected Int, found Int! (in the return value)

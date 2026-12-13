// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! {
	value := operation()
	return value
}
// expect-error: MS2001 4:14 unknown binding operation

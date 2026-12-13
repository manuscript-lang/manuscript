// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! {
	value := operation()
	return value
}
// expect-error: MS2001 4:14 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

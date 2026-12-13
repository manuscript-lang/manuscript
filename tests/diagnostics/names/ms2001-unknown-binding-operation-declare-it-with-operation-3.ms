// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! {
	return match operation() {
		ok(value) => operation()
		error(cause) => operation()
	}
}
// expect-error: MS2001 4:18 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 5:22 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 6:25 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

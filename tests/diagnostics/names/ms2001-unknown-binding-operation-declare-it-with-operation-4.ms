// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! {
	return match operation() {
		ok(value) => {
			operation()
			operation()
		}
		error(cause) => operation()
	}
}
// expect-error: MS2001 4:18 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 6:13 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 7:13 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 9:25 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

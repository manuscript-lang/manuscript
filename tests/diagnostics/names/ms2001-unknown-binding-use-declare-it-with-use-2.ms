// conform: tags=diagnostics
// conform: phase=check
fn f() Void {
	use(
		fn(value, other Int) {
			return value + other
		}
	)
}
// expect-error: MS2001 4:5 unknown binding use; run 'ms search use' to look up stdlib or project symbols

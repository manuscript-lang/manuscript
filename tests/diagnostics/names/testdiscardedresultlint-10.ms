// conform: tags=diagnostics,formatter,match,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:24 TestDiscardedResultLint
fn caller() Int! {
	return match operation() {
		ok(value) => {
			operation()
			operation()
		}
		error(cause) => operation()
	}
}
// expect-error: MS2001 5:18 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 7:13 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 8:13 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 10:25 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

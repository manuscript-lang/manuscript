// conform: tags=diagnostics,formatter,match,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:20 TestDiscardedResultLint
fn caller() Void {
	match operation() {
		ok(value) => operation()
		error(cause) => operation()
	}
}
// expect-error: MS2001 5:11 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 6:22 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols
// expect-error: MS2001 7:25 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:25 TestDiscardedResultLint
fn caller() Void {
	_ignored := operation()
}
// expect-error: MS2001 5:17 unknown binding operation

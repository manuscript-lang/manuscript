// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:16 TestDiscardedResultLint
fn caller() Void {
	operation()
}
// expect-error: MS2001 5:5 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

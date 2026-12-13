// conform: tags=closures,control-flow,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/result_lint_test.go:19 TestDiscardedResultLint
fn caller() Void {
	callback := fn() Void {
		if true {
			operation()
		}
	}
	callback()
}
// expect-error: MS2001 7:13 unknown binding operation; run 'ms search operation' to look up stdlib or project symbols

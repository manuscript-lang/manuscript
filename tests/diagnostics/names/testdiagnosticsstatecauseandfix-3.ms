// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:22 TestDiagnosticsStateCauseAndFix
fn f() Int {
	return missing
}
// expect-error: MS2001 5:12 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols

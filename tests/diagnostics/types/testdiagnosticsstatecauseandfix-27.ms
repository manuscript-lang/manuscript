// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:46 TestDiagnosticsStateCauseAndFix
fn f() Int {
	s := null
	return 0
}
// expect-error: MS3080 5:10 cannot infer type of null

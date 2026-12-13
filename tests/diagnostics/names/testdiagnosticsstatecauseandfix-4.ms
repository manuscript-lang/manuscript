// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:23 TestDiagnosticsStateCauseAndFix
fn f(x &Strin) Void {
	return
}
// expect-error: MS2001 4:9 unknown type Strin; did you mean 'String'?
// expect-fix: 4:9-4:14 "String"

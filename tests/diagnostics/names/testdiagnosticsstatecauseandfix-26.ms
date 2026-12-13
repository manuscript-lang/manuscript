// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:45 TestDiagnosticsStateCauseAndFix
fn f() Void {
	println("hi")
}
// expect-error: MS2001 5:5 unknown binding println; did you mean 'print'?
// expect-fix: 5:5-5:12 "print"

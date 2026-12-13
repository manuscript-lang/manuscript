// conform: tags=diagnostics,formatter,numbers,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:42 TestDiagnosticsStateCauseAndFix
fn f() Float {
	x Float := 3
	return x
}
// expect-error: MS3001 5:16 expected Float, found Int (in the initializer of 'x')
// expect-fix: 5:16-5:17 "3.0"

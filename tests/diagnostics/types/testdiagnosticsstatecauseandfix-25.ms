// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:44 TestDiagnosticsStateCauseAndFix
fn f() Int {
	return [1, 2].length
}
// expect-error: MS3001 5:19 expected Int, found fn() UInt64 (in the return value)
// expect-fix: 5:12-5:25 "[1, 2].length()"

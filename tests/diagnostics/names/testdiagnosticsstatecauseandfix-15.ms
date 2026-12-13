// conform: tags=diagnostics,formatter,lists,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:34 TestDiagnosticsStateCauseAndFix
fn f(values &List[Int]) Void {
	values.delete(0)
}
// expect-error: MS2001 5:12 unknown or ambiguous member delete on List[Int]; run 'ms search List' to see its members

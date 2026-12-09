// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:61 TestDiagnosticsStateCauseAndFix
fn positive(n Int) Bool {
	return n > 0
}

fn f() UInt {
	return [1].filter(positive).length()
}
// expect-exit: 0

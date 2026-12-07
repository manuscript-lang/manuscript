// conform: tags=diagnostics,formatter,optional,records,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/hints_test.go:30 TestDiagnosticsStateCauseAndFix
type Nullable {
	x Int
}

fn f(o Int?) Int {
	return 0
}
// expect-error: MS2001 4:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

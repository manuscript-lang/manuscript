// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/terse_data_test.go:39 TestTerseDataRejections
fn f() Void {
	m := {1: 2}
	void m
}
// expect-exit: 0

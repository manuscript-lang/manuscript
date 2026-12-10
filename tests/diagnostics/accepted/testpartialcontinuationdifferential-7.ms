// conform: tags=diagnostics,formatter,interpolation,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/parser/partial_continuation_test.go:98 TestPartialContinuationDifferential
fn later(letter &String = f"{1 + 2}", interface_name Int = 1) Int {
	return 1
}
// expect-exit: 0

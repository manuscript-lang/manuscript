// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/invalid_operand_test.go:18 TestInvalidOperandsReportOnce
fn f() Bool {
	x := nope
	return x and x
}
// expect-error: MS2001 5:10 unknown binding nope; run 'ms search nope' to look up stdlib or project symbols

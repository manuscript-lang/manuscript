// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/invalid_operand_test.go:16 TestInvalidOperandsReportOnce
fn f() Int {
	x := nope
	return x + x
}
// expect-error: MS2001 5:10 unknown binding nope; run 'ms search nope' to look up stdlib or project symbols

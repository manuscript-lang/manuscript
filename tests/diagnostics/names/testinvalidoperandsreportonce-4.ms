// conform: tags=diagnostics,formatter,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/invalid_operand_test.go:19 TestInvalidOperandsReportOnce
fn f() String {
	x := nope
	return "a" + x.foo + x.bar()
}
// expect-error: MS2001 5:10 unknown binding nope; run 'ms search nope' to look up stdlib or project symbols

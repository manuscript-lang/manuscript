// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/invalid_operand_test.go:17 TestInvalidOperandsReportOnce
X := nope
Y := X + X
// expect-error: MS2001 4:6 unknown binding nope; run 'ms search nope' to look up stdlib or project symbols

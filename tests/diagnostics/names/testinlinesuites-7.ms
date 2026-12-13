// conform: tags=control-flow,diagnostics,formatter,scope-cleanup,tier-core
// conform: phase=check,parse
// conform: origin=pkg/parser/parser_test.go:204 TestInlineSuites
fn f() Void {
	while true { break }
	for x in values { consume(x) }
}
// expect-error: MS2001 6:14 unknown binding values; run 'ms search values' to look up stdlib or project symbols
// expect-error: MS2001 6:23 unknown binding consume; run 'ms search consume' to look up stdlib or project symbols

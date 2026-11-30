// conform: tags=control-flow,diagnostics,formatter,scope-cleanup,tier-core
// conform: phase=check,parse
// conform: origin=pkg/parser/parser_test.go:204 TestInlineSuites
fn f() Void {
	while true { break }
	for x in values { consume(x) }
}
// expect-error: MS2001 6:14 unknown binding values; declare it with 'values := ...' before use, define 'fn values(...) T { ... }', or import it from a module
// expect-error: MS2001 6:23 unknown binding consume; declare it with 'consume := ...' before use, define 'fn consume(...) T { ... }', or import it from a module

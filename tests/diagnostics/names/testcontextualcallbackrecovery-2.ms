// conform: tags=closures,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/parser/parser_test.go:227 TestContextualCallbackRecovery
fn f() Void {
	use(fn(value, other Int) => return value + other)
}
// expect-error: MS2001 5:5 unknown binding use; run 'ms search use' to look up stdlib or project symbols

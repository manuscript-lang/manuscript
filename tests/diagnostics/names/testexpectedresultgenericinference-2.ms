// conform: tags=closures,diagnostics,formatter,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/contextual_generics_test.go:45 TestExpectedResultGenericInference
fn first() Void {
	callback fn() Int? := () => absent()
}
// expect-error: MS2001 5:33 unknown binding absent; run 'ms search absent' to look up stdlib or project symbols

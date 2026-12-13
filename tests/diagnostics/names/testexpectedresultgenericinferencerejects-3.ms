// conform: tags=closures,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/contextual_generics_test.go:90 TestExpectedResultGenericInferenceRejects
fn first() Void {
	callback fn(Int) Int := from_callback(() => fn(value Int = 4) => value)
	callback()
}
// expect-error: MS2001 5:29 unknown binding from_callback; run 'ms search from_callback' to look up stdlib or project symbols
// expect-error: MS3003 6:5 missing argument 1: Int in call to callback; pass it positionally, without a label

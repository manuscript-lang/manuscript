// conform: tags=closures,diagnostics,formatter,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/compiler/callbacks_test.go:121 TestInvalidCallbackPreservesIndependentDiagnostics
fn example() Void {
	names := [1, 2].map(item => missing).join(other_missing)
	conflict := apply(value: 1, transform: fn(item &String) => missing_result)
	wrong Int := "text"
	callback fn(Int) Int := () => missing_too
}
// expect-error: MS2001 5:33 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols
// expect-error: MS2001 6:17 unknown binding apply; run 'ms search apply' to look up stdlib or project symbols
// expect-error: MS3001 7:18 expected Int, found String (in the initializer of 'wrong')
// expect-error: MS3000 8:29 callback parameter count does not match its context; the context expects 1 parameter, found 0, so write exactly the parameters its context declares
// expect-error: MS2001 8:35 unknown binding missing_too; run 'ms search missing_too' to look up stdlib or project symbols

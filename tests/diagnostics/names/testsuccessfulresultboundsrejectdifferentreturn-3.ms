// conform: tags=control-flow,diagnostics,formatter,interpolation,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/result_bounds_test.go:65 TestSuccessfulResultBoundsRejectDifferentReturns
fn affine(n Int) Int! {
	if n < 0 { return error(Cause(f"negative {n}")) }
	return ok(n + 1)
}
// expect-error: MS2001 5:29 unknown binding Cause; declare it with 'Cause := ...' before use, define 'fn Cause(...) T { ... }', or import it from a module

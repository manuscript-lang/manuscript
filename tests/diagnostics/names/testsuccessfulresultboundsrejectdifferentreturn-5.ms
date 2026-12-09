// conform: tags=control-flow,diagnostics,formatter,match,optional,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/compiler/result_bounds_test.go:73 TestSuccessfulResultBoundsRejectDifferentReturns
fn affine(n Int) Int! {
	if n < 0 {
		return error(Cause(
			match n {
				value => {
					return ok(9223372036854775807)
				} null => "negative"
			}
		))
	}
	return ok(n + 1)
}
// expect-error: MS2001 6:22 unknown binding Cause; declare it with 'Cause := ...' before use, define 'fn Cause(...) T { ... }', or import it from a module

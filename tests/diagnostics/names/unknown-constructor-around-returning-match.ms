// conform: tags=diagnostics,match,try-result
// conform: phase=check
// A `match` that returns, written inside the argument of an unknown constructor.
fn affine(n Int) Cause! {
	if n < 0 {
		return ok(
			Cause(
				match n {
					0 => {
						return error(Error("zero"))
					} _ => "negative"
				}
			)
		)
	}
	return error(Error("positive"))
}
// expect-error: MS2001 4:18 unknown type Cause
// expect-error: MS2001 7:13 unknown binding Cause

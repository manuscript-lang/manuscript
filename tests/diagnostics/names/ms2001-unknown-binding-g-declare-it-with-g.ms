// conform: tags=diagnostics
// conform: phase=check
fn f(x Int?) Void! {
	match x {
		n => {
			g(n)?
			return ok()
		}
		null => return ok()
	}
}
// expect-error: MS2001 6:13 unknown binding g

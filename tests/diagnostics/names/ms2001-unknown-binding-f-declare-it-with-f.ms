// conform: tags=diagnostics
// conform: phase=check
fn first() Int {
	r Int! := f()
	return h(r)
}
// expect-error: MS2001 4:15 unknown binding f
// expect-error: MS2001 5:12 unknown binding h

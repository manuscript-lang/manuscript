// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
	if a {
		return 1
	} else if foo(a) {
		return 2
	}

	return 3
}
// expect-error: MS2001 4:8 unknown binding a
// expect-error: MS2001 6:15 unknown binding foo; run 'ms search foo' to look up stdlib or project symbols

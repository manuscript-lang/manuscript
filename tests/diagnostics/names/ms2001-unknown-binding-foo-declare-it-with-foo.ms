// conform: tags=diagnostics
// conform: phase=check
fn f() Int {
	while foo(a) {
		if b {
			return 1
		}
		return 2
	}

	return 3
}
// expect-error: MS2001 4:11 unknown binding foo
// expect-error: MS2001 5:12 unknown binding b

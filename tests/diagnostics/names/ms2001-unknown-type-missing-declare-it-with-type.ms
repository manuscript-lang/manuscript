// conform: tags=diagnostics
// conform: phase=check
fn peek() Missing {
	return 0
}

fn f() Int {
	match peek() {
		x => {
			return x
		}
		null => {
			return 0
		}
	}
}
// expect-error: MS2001 3:11 unknown type Missing; run 'ms search Missing' to look up standard or project types

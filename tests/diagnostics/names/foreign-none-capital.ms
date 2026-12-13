// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn f() Int? {
	return None
}
// expect-error: MS2001 5:12 unknown binding None
// expect-fix: 5:12-5:16 "null"

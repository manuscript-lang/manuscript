// conform: tags=diagnostics,parser,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn f() Void {
	a := undefined
}
// expect-error: MS2001 5:10 unknown binding undefined
// expect-fix: 5:10-5:19 "null"

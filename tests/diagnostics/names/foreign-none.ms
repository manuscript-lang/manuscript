// conform: tags=diagnostics,parser,tier-core
// conform: phase=check
// conform: origin=foreign-syntax diagnostics
fn f() Void {
	a := none
}
// expect-error: MS2001 5:10 unknown binding none
// expect-fix: 5:10-5:14 "null"

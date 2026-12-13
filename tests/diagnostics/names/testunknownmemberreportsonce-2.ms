// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/member_cascade_test.go:17 TestUnknownMemberReportsOnce
fn f() Int {
	x := 1
	y Int := x.foo
	return y
}
// expect-error: MS2001 6:16 unknown or ambiguous member foo on Int; run 'ms search Int' to see its members

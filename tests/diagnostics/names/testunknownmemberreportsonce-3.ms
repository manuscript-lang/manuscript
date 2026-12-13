// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/member_cascade_test.go:18 TestUnknownMemberReportsOnce
fn g(v Int) Int {
	return v
}

fn f() Int {
	x := 1
	return g(v: x.foo())
}
// expect-error: MS2001 10:19 unknown or ambiguous member foo on Int; run 'ms search Int' to see its members

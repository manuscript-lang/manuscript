// conform: tags=diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/member_cascade_test.go:16 TestUnknownMemberReportsOnce
fn f[T](a &T) T {
	return a.foo()
}
// expect-error: MS2001 5:14 unknown or ambiguous member foo on T

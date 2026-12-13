// conform: tags=control-flow,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_suite_header_test.go:20 TestFormatMovesSuiteWithMisindentedHeaderClose
fn f() Int {
	while foo(a) {
		if b {
			return 1
		}
		return 2
	}

	return 3
}
// expect-error: MS2001 5:11 unknown binding foo; run 'ms search foo' to look up stdlib or project symbols
// expect-error: MS2001 6:12 unknown binding b

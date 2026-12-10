// conform: tags=diagnostics,formatter,lists,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_match_test.go:11 TestFormatMatchExpressions
fn read(values &List[Int]) Int {
	result := match values.first() {
		number => {
			doubled := number * 2
			doubled
		}
		null => return 0
	}

	return result
}
// expect-exit: 0

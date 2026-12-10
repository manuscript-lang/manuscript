// conform: tags=diagnostics,formatter,lists,match,optional,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/lsp/match_test.go:9 TestMatchExpressionAndIndexReferences
fn read(values &List[Int], index UInt) Int {
	result := match values.take(index).first() {
		number => {
			doubled := number * 2
			doubled
		}
		null => 0
	}

	return result
}
// expect-exit: 0

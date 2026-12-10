// conform: tags=closures,diagnostics,lists,tier-core
// conform: phase=check
// conform: origin=pkg/tooling/format/format_layout_test.go:438 TestFormatExpressionLayouts
fn work() Bool {
	return (
		[[1, 2], [3]].flat_map(
			transform: fn(value &List[Int]) List[Int] => return value.clone()
		) == [1, 2, 3]
	)
}
// expect-exit: 0

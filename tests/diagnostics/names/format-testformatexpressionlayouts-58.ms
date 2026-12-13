// conform: tags=closures,control-flow,diagnostics,tier-core
// conform: phase=check
// conform: origin=pkg/tooling/format/format_layout_test.go:422 TestFormatExpressionLayouts
fn work() Int {
	return apply(
		value: 3,
		transform: fn(value Int) Int {
			if value == 0 { return 0 } next := value + 1
			return next
		}
	)
}
// expect-error: MS2001 5:12 unknown binding apply; run 'ms search apply' to look up stdlib or project symbols

// conform: tags=control-flow,diagnostics,tier-core
// conform: phase=check
// conform: origin=pkg/tooling/format/format_layout_test.go:275 TestFormatExpressionLayouts
fn work() Int {
	if active and allowed and remaining > 0 { return 1 }
	return 0
}
// expect-error: MS2001 5:8 unknown binding active
// expect-error: MS2001 5:19 unknown binding allowed
// expect-error: MS2001 5:31 unknown binding remaining

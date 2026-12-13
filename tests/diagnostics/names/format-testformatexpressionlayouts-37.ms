// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:300 TestFormatExpressionLayouts
fn work() Bool {
	return active or allowed and remaining > 0 or fallback
}
// expect-error: MS2001 5:12 unknown binding active
// expect-error: MS2001 5:22 unknown binding allowed
// expect-error: MS2001 5:34 unknown binding remaining
// expect-error: MS2001 5:51 unknown binding fallback

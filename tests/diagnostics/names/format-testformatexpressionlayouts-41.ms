// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:318 TestFormatExpressionLayouts
fn work() Bool {
	return active or allowed and remaining > 0
}
// expect-error: MS2001 5:12 unknown binding active; run 'ms search active' to look up stdlib or project symbols
// expect-error: MS2001 5:22 unknown binding allowed; run 'ms search allowed' to look up stdlib or project symbols
// expect-error: MS2001 5:34 unknown binding remaining; run 'ms search remaining' to look up stdlib or project symbols

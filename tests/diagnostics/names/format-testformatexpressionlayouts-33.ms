// conform: tags=control-flow,diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:271 TestFormatExpressionLayouts
fn work() Int {
	if active and allowed and remaining > 0 { return 1 }
	return 0
}
// expect-error: MS2001 5:8 unknown binding active; run 'ms search active' to look up stdlib or project symbols
// expect-error: MS2001 5:19 unknown binding allowed; run 'ms search allowed' to look up stdlib or project symbols
// expect-error: MS2001 5:31 unknown binding remaining; run 'ms search remaining' to look up stdlib or project symbols

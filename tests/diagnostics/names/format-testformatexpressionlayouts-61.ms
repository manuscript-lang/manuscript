// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:448 TestFormatExpressionLayouts
fn work(value Bool = active and allowed and remaining > 0) Bool => return value
// expect-error: MS2001 4:22 unknown binding active; run 'ms search active' to look up stdlib or project symbols
// expect-error: MS2001 4:33 unknown binding allowed; run 'ms search allowed' to look up stdlib or project symbols
// expect-error: MS2001 4:45 unknown binding remaining; run 'ms search remaining' to look up stdlib or project symbols

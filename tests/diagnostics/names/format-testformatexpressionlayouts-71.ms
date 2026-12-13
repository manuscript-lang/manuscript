// conform: tags=control-flow,diagnostics,formatter,interpolation,scope-cleanup,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:517 TestFormatExpressionLayouts
fn work() String {
	values := [1, 2, 3]
	text := f"# A deliberately long literal with {format(value: "nested text")} that must retain its exact original spelling."
	if enabled { return text }

	return text
}
// expect-error: MS2001 6:51 unknown binding format; run 'ms search format' to look up stdlib or project symbols
// expect-error: MS2001 7:8 unknown binding enabled; run 'ms search enabled' to look up stdlib or project symbols

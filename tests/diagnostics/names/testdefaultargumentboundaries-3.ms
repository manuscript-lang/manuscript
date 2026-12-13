// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/defaults_test.go:16 TestDefaultArgumentBoundaries
fn f(value Int = value) Int {
	return value
}
// expect-error: MS2001 4:18 unknown binding value; run 'ms search value' to look up stdlib or project symbols

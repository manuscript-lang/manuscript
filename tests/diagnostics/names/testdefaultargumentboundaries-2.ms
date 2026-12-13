// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/defaults_test.go:15 TestDefaultArgumentBoundaries
fn f(first Int = second, second Int = 2) Int {
	return first
}
// expect-error: MS2001 4:18 unknown binding second; run 'ms search second' to look up stdlib or project symbols

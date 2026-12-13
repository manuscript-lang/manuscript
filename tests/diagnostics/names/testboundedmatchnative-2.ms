// conform: tags=diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:61 TestBoundedMatchNative
fn probe() Int {
	shapes := [Shape.Circle(2)]
	return area(shapes.get(2))
}

export fn main() Int {
	return probe()
}
// expect-error: MS2001 5:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 6:12 unknown binding area; run 'ms search area' to look up stdlib or project symbols

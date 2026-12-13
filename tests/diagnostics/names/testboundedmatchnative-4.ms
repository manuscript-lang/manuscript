// conform: tags=diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:73 TestBoundedMatchNative
fn fail() UInt {
	return 1 / "".length()
}

export fn main() Int {
	shapes := [Shape.Circle(2)]
	return area(shapes.get(fail() * 0))
}
// expect-error: MS2001 9:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 10:12 unknown binding area; run 'ms search area' to look up stdlib or project symbols

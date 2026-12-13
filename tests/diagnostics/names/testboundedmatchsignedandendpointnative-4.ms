// conform: tags=control-flow,diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:171 TestBoundedMatchSignedAndEndpointNative
export fn main() Int {
	shapes := [Shape.Circle(2)]
	if area(shapes.get(2, Shape.Tri(7))) != 7 { return 1 }

	return 0
}
// expect-error: MS2001 5:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 6:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols

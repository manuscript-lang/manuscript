// conform: tags=control-flow,diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:158 TestBoundedMatchSignedAndEndpointNative
export fn main() Int {
	shapes := [Shape.Circle(-3), Shape.Square(4), Shape.Tri(-1)]
	if area(shapes.get(0)) != 4 { return 1 }
	if area(shapes.get(1)) != -8 { return 2 }

	return 0
}
// expect-error: MS2001 5:16 unknown binding Shape
// expect-error: MS2001 5:34 unknown binding Shape
// expect-error: MS2001 5:51 unknown binding Shape
// expect-error: MS2001 6:8 unknown binding area
// expect-error: MS2001 7:8 unknown binding area

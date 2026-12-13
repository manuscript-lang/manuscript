// conform: tags=control-flow,diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:164 TestBoundedMatchSignedAndEndpointNative
export fn main() Int {
	shapes := [
		Shape.Square(3037000499), Shape.Square(-3037000499), Shape.Circle(-3037000499)
	]
	if area(shapes.get(0)) != 9223372030926249001 { return 1 }
	if area(shapes.get(1)) != 9223372030926249001 { return 2 }
	if area(shapes.get(2)) != -9111001497 { return 3 }

	return 0
}
// expect-error: MS2001 6:9 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 6:35 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 6:62 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 8:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 9:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 10:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols

// conform: tags=control-flow,diagnostics,faults,formatter,mutation,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:79 TestBoundedMatchNative
export fn main() Int {
	shapes := [Shape.Circle(2)]
	var sum = 9223372036854775807
	var i = 0

	while i < 2 {
		sum += area(shapes.get(0))
		i += 1
	}

	return sum
}
// expect-error: MS2001 5:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 10:16 unknown binding area; run 'ms search area' to look up stdlib or project symbols

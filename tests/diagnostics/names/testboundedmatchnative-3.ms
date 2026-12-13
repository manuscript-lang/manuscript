// conform: tags=diagnostics,faults,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/match_bounds_test.go:67 TestBoundedMatchNative
fn unknown(s &Shape) Int => return area(s)

export fn main() Int {
	shapes := [Shape.Circle(2)]
	good := area(shapes.get(0))
	return unknown(Shape.Square(9223372036854775807))
}
// expect-error: MS2001 4:15 unknown type Shape; did you mean 'Shared'?
// expect-fix: 4:15-4:20 "Shared"
// expect-error: MS2001 4:36 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 7:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 8:13 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 9:20 unknown binding Shape; did you mean 'shapes'?
// expect-fix: 9:20-9:25 "shapes"

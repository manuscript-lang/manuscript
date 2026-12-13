// conform: tags=diagnostics
// conform: phase=check
fn unknown(s &Shape) Int => return area(s)

export fn main() Int {
	shapes := [Shape.Circle(2)]
	good := area(shapes.get(0))
	return unknown(Shape.Square(9223372036854775807))
}
// expect-error: MS2001 3:15 unknown type Shape; did you mean 'Shared'?
// expect-fix: 3:15-3:20 "Shared"
// expect-error: MS2001 3:36 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 6:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 7:13 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 8:20 unknown binding Shape; did you mean 'shapes'?
// expect-fix: 8:20-8:25 "shapes"

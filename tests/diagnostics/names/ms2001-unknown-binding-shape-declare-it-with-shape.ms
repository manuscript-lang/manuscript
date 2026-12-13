// conform: tags=diagnostics
// conform: phase=check
fn probe() Int {
	shapes := [Shape.Circle(2), Shape.Square(3), Shape.Tri(4)]
	var sum = 0
	var i = 0

	while i < 321 {
		sum += area(shapes.get(i % 3))
		i += 1
	}

	return sum
}
// expect-error: MS2001 4:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 4:33 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 4:50 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 9:16 unknown binding area; run 'ms search area' to look up stdlib or project symbols

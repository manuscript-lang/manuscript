// conform: tags=diagnostics
// conform: phase=check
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
// expect-error: MS2001 4:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 9:16 unknown binding area; run 'ms search area' to look up stdlib or project symbols

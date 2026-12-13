// conform: tags=diagnostics
// conform: phase=check
fn fail() Int {
	return 1 / 0
}

export fn main() Int {
	shapes := [Shape.Circle(2)]
	return area(shapes.get(fail() * 0))
}
// expect-error: MS3000 4:14 division by zero always faults; guard the divisor or use a nonzero constant
// expect-error: MS2001 8:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 9:12 unknown binding area; run 'ms search area' to look up stdlib or project symbols

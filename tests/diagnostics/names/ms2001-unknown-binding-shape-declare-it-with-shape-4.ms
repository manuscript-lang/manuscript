// conform: tags=diagnostics
// conform: phase=check
export fn main() Int {
	shapes := [Shape.Circle(-3), Shape.Square(4), Shape.Tri(-1)]
	if area(shapes.get(0)) != -10 { return 1 }
	if area(shapes.get(1)) != 6 { return 2 }
	if area(shapes.get(2)) != -1 { return 3 }
	if area(shapes.get(-1)) != -1 { return 4 }

	return 0
}
// expect-error: MS2001 4:16 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 4:34 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 4:51 unknown binding Shape; run 'ms search Shape' to look up stdlib or project symbols
// expect-error: MS2001 5:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 6:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 7:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols
// expect-error: MS2001 8:8 unknown binding area; run 'ms search area' to look up stdlib or project symbols

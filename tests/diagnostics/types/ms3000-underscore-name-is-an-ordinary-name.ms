// conform: tags=diagnostics
// conform: phase=check
fn g() Int {
	_x := 1
	return 2
}
// expect-error: MS3000 4:5 local binding _x is never read; remove it, use it, or write '_' to ignore it

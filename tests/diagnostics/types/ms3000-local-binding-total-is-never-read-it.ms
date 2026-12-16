// conform: tags=diagnostics
// conform: phase=check
fn answer() Int {
	var total = 0
	total += 2
	return 0
}
// expect-error: MS3000 4:9 local binding total is never read; remove it, use it, or write '_' to ignore it

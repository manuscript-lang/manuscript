// conform: tags=diagnostics
// conform: phase=check
fn main() Void {
	total := 3
	print("total: {total}")
}
// expect-error: MS3000 4:5 local binding total is never read; remove it, use it, or write '_' to ignore it

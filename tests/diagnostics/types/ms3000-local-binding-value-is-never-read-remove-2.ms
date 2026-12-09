// conform: tags=diagnostics
// conform: phase=check
fn call() Void {
	value Int? := 4
}
// expect-error: MS3000 4:5 local binding value is never read; remove it, use it, or write '_' to ignore it

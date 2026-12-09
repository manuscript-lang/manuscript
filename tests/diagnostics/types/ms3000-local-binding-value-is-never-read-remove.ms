// conform: tags=diagnostics
// conform: phase=check
test "native module identity" {
	value := 1
}
// expect-error: MS3000 4:5 local binding value is never read; remove it, use it, or write '_' to ignore it

// conform: tags=diagnostics
// conform: phase=check
test "continues after numeric faults" {
	valid := 1
}
// expect-error: MS3000 4:5 local binding valid is never read; remove it, use it, or write '_' to ignore it

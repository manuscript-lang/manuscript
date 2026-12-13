// conform: tags=diagnostics
// conform: phase=check
fn work() Int {
	if active and allowed and remaining > 0 { return 1 }
	return 0
}
// expect-error: MS2001 4:8 unknown binding active
// expect-error: MS2001 4:19 unknown binding allowed
// expect-error: MS2001 4:31 unknown binding remaining

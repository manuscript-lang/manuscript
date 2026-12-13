// conform: tags=diagnostics
// conform: phase=check
fn work() Int {
	if active and allowed and remaining > 0 { return 1 }
	return 0
}
// expect-error: MS2001 4:8 unknown binding active; run 'ms search active' to look up stdlib or project symbols
// expect-error: MS2001 4:19 unknown binding allowed; run 'ms search allowed' to look up stdlib or project symbols
// expect-error: MS2001 4:31 unknown binding remaining; run 'ms search remaining' to look up stdlib or project symbols

// conform: tags=diagnostics
// conform: phase=check
fn value() Int {
	return sum(left: read(1), right: 2)
}
// expect-error: MS2001 4:12 unknown binding sum; run 'ms search sum' to look up stdlib or project symbols

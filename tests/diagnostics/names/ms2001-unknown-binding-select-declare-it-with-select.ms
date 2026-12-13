// conform: tags=diagnostics
// conform: phase=check
fn run() Int {
	return select[Int](1, last: 3, value => value + 1)
}
// expect-error: MS2001 4:12 unknown binding select; run 'ms search select' to look up stdlib or project symbols

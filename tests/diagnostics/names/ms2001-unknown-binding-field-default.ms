// conform: tags=diagnostics,tier-core
// conform: phase=check
type Box {
	n Int = missing_a
}

export fn main() Int {
	b := Box()
	return b.n
}
// expect-error: MS2001 4:13 unknown binding missing_a; run 'ms search missing_a' to look up stdlib or project symbols

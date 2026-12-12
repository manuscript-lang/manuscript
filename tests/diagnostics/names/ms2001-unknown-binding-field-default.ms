// conform: tags=diagnostics,tier-core
// conform: phase=check
type Box {
	n Int = missing_a
}

export fn main() Int {
	b := Box()
	return b.n
}
// expect-error: MS2001 4:13 unknown binding missing_a; declare it with 'missing_a := ...' before use, define 'fn missing_a(...) T { ... }', or import it from a module

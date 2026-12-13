// conform: tags=diagnostics
// conform: phase=check
// café 🦀
fn use(value &Envelope) Int {
	match value {
		Pair(_, NotFound) => return 1
	}
}
// expect-error: MS2001 4:15 unknown type Envelope; run 'ms search Envelope' to look up standard or project types

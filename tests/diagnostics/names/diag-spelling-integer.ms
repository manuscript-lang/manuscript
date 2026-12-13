// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	a Integer := 1
}
// expect-error: MS2001 5:7 unknown type Integer; run 'ms search Integer' to look up standard or project types

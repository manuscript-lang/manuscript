// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	a := Object.keys(1)
}
// expect-error: MS2001 5:10 unknown binding Object; run 'ms search Object' to look up stdlib or project symbols

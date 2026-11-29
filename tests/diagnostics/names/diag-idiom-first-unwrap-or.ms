// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	a := [1].first().unwrap_or(0)
}
// expect-error: MS2001 5:22 unknown or ambiguous member unwrap_or on Int?; read an Optional with `x or default` or `if x != null { ... }`

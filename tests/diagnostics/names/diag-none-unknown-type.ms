// conform: tags=diagnostics,optional,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	y Option[Int] := null
}
// expect-error: MS2001 5:7 unknown type Option; run 'ms search Option' to look up standard or project types

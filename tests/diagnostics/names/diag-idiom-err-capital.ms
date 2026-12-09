// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	a := Err(1)
}
// expect-error: MS2001 5:10 unknown binding Err; write error(Error("...")) for a failed Result
// expect-fix: 5:10-5:13 "error"

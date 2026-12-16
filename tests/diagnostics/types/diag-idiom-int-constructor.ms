// conform: tags=diagnostics,types,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	a := Int("1")
}
// expect-error: MS3000 5:10 Int is a built-in type with no constructor; write a literal or call a conversion function

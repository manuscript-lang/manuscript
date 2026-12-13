// conform: tags=diagnostics,maps,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn main() Void {
	m := Map[String, Int]()
	m.set(1, 2)
}
// expect-error: MS2001 6:7 unknown or ambiguous member set on Map[String, Int]; did you mean 'get'?
// expect-fix: 6:7-6:10 "get"

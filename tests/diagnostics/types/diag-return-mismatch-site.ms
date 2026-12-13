// conform: tags=diagnostics,types,try-result,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
fn f() Int! {
	return 1
}

fn main() Void {
	return
}
// expect-error: MS3001 5:12 expected Int!, found Int (in the return value)

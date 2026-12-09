// conform: tags=diagnostics
// conform: phase=check
fn operation() Void! => ok()

fn f() Int! {
	operation()?
	return ok(1)
}
// expect-exit: 0

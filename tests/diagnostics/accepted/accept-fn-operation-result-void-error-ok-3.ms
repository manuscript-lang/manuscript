// conform: tags=diagnostics
// conform: phase=check
fn operation() Void! => ok()

fn caller() Int! {
	operation()?
	return ok(1)
}
// expect-exit: 0

// conform: tags=diagnostics
// conform: phase=check
fn operation() Void! => ok()

test "valid" {
	operation()?
}
// expect-exit: 0

// conform: tags=diagnostics
// conform: phase=check
fn operation() Int! => ok(1)

fn f() Int! {
	operation()?
	return ok(1)
}
// expect-error: MS3000 6:5 a standalone '?' requires a Void success value, found Int; use 'name := call()?' to keep the value or 'return call()?' to return it

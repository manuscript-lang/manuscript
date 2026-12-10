// conform: tags=diagnostics,try-result,tier-core
// conform: phase=check
fn relay(error &Error) Int! {
	return error(error)
}
// expect-error: MS3000 4:12 error is not a function (it has type Error); the local `error` hides the case error(...), so rename the local

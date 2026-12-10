// conform: tags=diagnostics,try-result
// conform: phase=check
// `T!` is the only spelling of a Result type.
fn port(text &String) Result[Int, Error] {
	return ok(text.length().to_int())
}
// expect-error: MS1000 4:23-4:41 there is no Result[...] spelling; write T! instead, e.g. Int! or (fn(Int) Int)! (the failure is always Error)
// expect-fix: 4:23-4:41 "Int!"

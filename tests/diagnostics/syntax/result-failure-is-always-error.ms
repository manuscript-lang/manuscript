// conform: tags=diagnostics,try-result
// conform: phase=check
// A result's failure is always `Error`: no other type may follow `!`.
fn port(text &String) Int!String {
	return error(Error(text.clone()))
}
// expect-error: MS1000 4:27-4:33 a result's failure is always Error; write Int! and return error(Error("..."))

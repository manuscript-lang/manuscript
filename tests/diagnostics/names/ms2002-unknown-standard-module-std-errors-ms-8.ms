// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn checked(n Int) Int! {
	if n < 0 {
		return error(TextError("negative"))
	}
	return ok(n + 1)
}

fn chain(n Int) Int! {
	value := checked(n)?
	return ok(value)
}

export fn main() Int {
	return chain(9223372036854775807).get()
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 7:22 unknown binding TextError; run 'ms search TextError' to look up stdlib or project symbols

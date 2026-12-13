// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

export fn load(n Int) Int! {
	return ok(n)
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules

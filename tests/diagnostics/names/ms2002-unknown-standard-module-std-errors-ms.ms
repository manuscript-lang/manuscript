// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn fail() Int! {
	return error(TextError("boom"))
}

fn use() Void {
	fail()
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 6:18 unknown binding TextError; run 'ms search TextError' to look up stdlib or project symbols
// expect-error: MS3000 10:5 this statement discards Int!, so a failure would be lost; write a trailing '?' to propagate it, 'if value := x' or 'match' to handle it, or 'void ...' to drop it on purpose

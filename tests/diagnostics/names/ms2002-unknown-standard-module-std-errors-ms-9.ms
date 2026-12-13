// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn deep(value &Int!) Int {
	return value.get()
}

export fn main() Int {
	return deep(error(TextError("expected failure")))
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 10:23 unknown binding TextError; run 'ms search TextError' to look up stdlib or project symbols

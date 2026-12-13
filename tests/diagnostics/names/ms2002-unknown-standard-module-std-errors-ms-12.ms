// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn crash(cause &TextError) Int {
	return 1 / 0
}

export fn main() Int {
	value Int! := error(TextError("expected failure"))
	return value.or_else(crash)
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 5:17 unknown type TextError; run 'ms search TextError' to look up standard or project types
// expect-error: MS3000 6:14 division by zero always faults; guard the divisor or use a nonzero constant
// expect-error: MS2001 10:25 unknown binding TextError; run 'ms search TextError' to look up stdlib or project symbols
// expect-error: MS3001 11:18 expected Int, found Int! (in the return value)

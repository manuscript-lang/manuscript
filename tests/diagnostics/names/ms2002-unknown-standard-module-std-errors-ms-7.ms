// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn crash() TextError {
	return TextError((1 / 0).to_string())
}

fn main() Void {
	value Int? := null
	result := value.ok_or_else(crash)
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 5:12 unknown type TextError; run 'ms search TextError' to look up standard or project types
// expect-error: MS2001 6:12 unknown binding TextError; run 'ms search TextError' to look up stdlib or project symbols
// expect-error: MS2001 11:21 unknown or ambiguous member ok_or_else on Int?; a nullable has no methods of its own: test 'x != null', default with 'x or default', or unwrap with '?'

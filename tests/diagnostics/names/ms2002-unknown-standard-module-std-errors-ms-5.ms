// conform: tags=diagnostics
// conform: phase=check
import MissingValue from "@std/errors.ms"  // keep

fn first(
	values &List[Int]
) Int! => values.first().ok_or(Error("missing"))
// expect-error: MS2002 3:8-3:20 unknown standard module @std/errors.ms; run 'ms search' to list standard modules
// expect-error: MS2001 7:26 unknown or ambiguous member ok_or on Int?; a nullable has no methods of its own: test 'x != null', default with 'x or default', or unwrap with '?'

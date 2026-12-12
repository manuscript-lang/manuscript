// conform: tags=diagnostics
// conform: phase=check
import MissingValue from "@std/errors.ms"  // keep

fn first(
	values &List[Int]
) Int! => values.first().ok_or(Error("missing"))
// expect-error: MS2002 3:8-3:20 unknown standard module @std/errors.ms
// expect-error: MS2001 7:26 unknown or ambiguous member ok_or on Int?; ok_or is a function here, not a method of Int?: call it as ok_or(value) with the value as an argument, or declare it as a method with `fn Int?.ok_or()`

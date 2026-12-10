// conform: tags=diagnostics
// conform: phase=check
import MissingValue from "@std/errors.ms"  // keep

fn first(
	values &List[Int]
) Int! => values.first().ok_or(Error("missing"))
// expect-error: MS2002 3:8-3:20 unknown standard module @std/errors.ms
// expect-error: MS3000 7:26 a nullable has no method `ok_or`; write `ok_or(x, cause)`
// expect-fix: 7:11-7:49 "ok_or(values.first(), Error(\"missing\"))"

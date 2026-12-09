// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

export fn main() Int {
	value Int! := ok(0)
	extract := value.err
	return extract().text.scalar_length()
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms
// expect-error: MS2001 8:22 unknown or ambiguous member text on Error; available: details, kind, message

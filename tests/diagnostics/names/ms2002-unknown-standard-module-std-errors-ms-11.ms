// conform: tags=diagnostics
// conform: phase=check
import TextError from "@std/errors.ms"

fn crash(value Int) Int {
	return 1 / value
}

export fn main() Int {
	value Int! := ok(0)
	return value.map(crash).get()
}
// expect-error: MS2002 3:8-3:17 unknown standard module @std/errors.ms; run 'ms search' to list standard modules

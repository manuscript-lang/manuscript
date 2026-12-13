// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

fn crash(value Int) Int? {
	return (1 / value)
}

export fn main() Int {
	value Int? := 0
	return value.and_then(crash) or panic("called get() on null")
}
// expect-error: MS2001 11:18 unknown or ambiguous member and_then on Int?; a nullable has no methods of its own: test 'x != null', default with 'x or default', or unwrap with '?'

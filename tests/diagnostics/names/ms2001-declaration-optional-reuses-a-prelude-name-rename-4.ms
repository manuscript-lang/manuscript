// conform: tags=diagnostics
// conform: phase=check
import panic from "@std/core.ms"

enum Nullable[T] {
	T
	null
}

fn wrong(value Int?) Int {
	return value or panic("called get() on null")
}
// expect-error: MS2001 5:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

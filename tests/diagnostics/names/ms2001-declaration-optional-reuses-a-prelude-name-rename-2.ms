// conform: tags=diagnostics
// conform: phase=check
enum Nullable[T] {
	T
	null
}

fn wrong(value Int?) Int! => ok_or(value, Error("missing"))
// expect-error: MS2001 3:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

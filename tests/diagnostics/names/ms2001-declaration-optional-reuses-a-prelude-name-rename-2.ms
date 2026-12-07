// conform: tags=diagnostics
// conform: phase=check
enum Nullable[T] {
	T
	null
}

fn wrong(value Int?) Result[Int, String] => ok_or(value, "missing")
// expect-error: MS2001 3:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

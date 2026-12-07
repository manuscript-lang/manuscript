// conform: tags=diagnostics
// conform: phase=check
enum Nullable[T] {
	T
	null
}

fn f(value Int?) Void => return

fn call() Void => f(4)
// expect-error: MS2001 3:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

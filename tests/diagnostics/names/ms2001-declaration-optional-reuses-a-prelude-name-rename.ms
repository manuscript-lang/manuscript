// conform: tags=diagnostics
// conform: phase=check
type Nullable {
	x Int
}

fn f(o Int?) Int {
	return 0
}
// expect-error: MS2001 3:1 declaration Nullable reuses a prelude name; rename it, because Nullable always refers to the standard declaration

// conform: tags=diagnostics
// conform: phase=check
enum Result[T] {
	ok(value T)
	error(cause Error)
}

fn wrong(value &Int!) Int? => value.to_optional()
// expect-error: MS2001 3:1 declaration Result reuses a prelude name; rename it, because Result always refers to the standard declaration

// conform: tags=diagnostics
// conform: phase=check
fn caller() Int! {
	return match operation() {
		ok(value) => operation()
		error(cause) => operation()
	}
}
// expect-error: MS2001 4:18 unknown binding operation; declare it with 'operation := ...' before use, define 'fn operation(...) T { ... }', or import it from a module
// expect-error: MS2001 5:22 unknown binding operation; declare it with 'operation := ...' before use, define 'fn operation(...) T { ... }', or import it from a module
// expect-error: MS2001 6:25 unknown binding operation; declare it with 'operation := ...' before use, define 'fn operation(...) T { ... }', or import it from a module

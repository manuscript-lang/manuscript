// conform: tags=diagnostics
// conform: phase=check
fn work() String {
	values := [1, 2, 3]
	text := f"# A deliberately long literal with {format(value: "nested text")} that must retain its exact original spelling."
	if enabled { return text }

	return text
}
// expect-error: MS2001 5:51 unknown binding format; declare it with 'format := ...' before use, define 'fn format(...) T { ... }', or import it from a module
// expect-error: MS2001 6:8 unknown binding enabled; declare it with 'enabled := ...' before use, define 'fn enabled(...) T { ... }', or import it from a module

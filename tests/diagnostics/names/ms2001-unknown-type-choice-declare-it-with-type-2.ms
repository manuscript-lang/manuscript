// conform: tags=diagnostics
// conform: phase=check
fn choose(value &Choice) Int {
	match value {
		first => return 1
		second => return 2
		third => {
			result := calculate()
			return result
		}
		_ => return 0
	}

	return 3
}
// expect-error: MS2001 3:18 unknown type Choice; declare it with 'type Choice { ... }' / 'enum Choice { ... }' / 'interface Choice { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 8:23 unknown binding calculate; declare it with 'calculate := ...' before use, define 'fn calculate(...) T { ... }', or import it from a module

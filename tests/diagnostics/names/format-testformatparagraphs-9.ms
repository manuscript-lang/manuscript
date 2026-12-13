// conform: tags=diagnostics,formatter,match,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_paragraphs_test.go:128 TestFormatParagraphs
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
// expect-error: MS2001 4:18 unknown type Choice; declare it with 'type Choice { ... }' / 'enum Choice { ... }' / 'interface Choice { ... }', declare it as a type parameter, or import it
// expect-error: MS2001 9:23 unknown binding calculate; declare it with 'calculate := ...' before use, define 'fn calculate(...) T { ... }', or import it from a module

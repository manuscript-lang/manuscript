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
// expect-error: MS2001 4:18 unknown type Choice
// expect-error: MS2001 9:23 unknown binding calculate

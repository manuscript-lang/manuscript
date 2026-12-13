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
// expect-error: MS2001 3:18 unknown type Choice; run 'ms search Choice' to look up standard or project types
// expect-error: MS2001 8:23 unknown binding calculate; run 'ms search calculate' to look up stdlib or project symbols

// conform: tags=diagnostics
// conform: phase=check
fn probe() String {
	var b = List[String]()
	var i = 0

	while i < 321 {
		b.append("x")
		i += 1
	}

	return b.freeze()
}
// expect-error: MS2001 12:14 unknown or ambiguous member freeze on List[String]; run 'ms search List' to see its members

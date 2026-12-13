// conform: tags=diagnostics
// conform: phase=check
fn wrong(value &Int!) Bool {
	return value.is_some()
}
// expect-error: MS2001 4:18 unknown or ambiguous member is_some on Int!; run 'ms search Result' to see its members

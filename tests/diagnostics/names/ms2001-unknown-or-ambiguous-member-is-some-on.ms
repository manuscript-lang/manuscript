// conform: tags=diagnostics
// conform: phase=check
fn wrong(value &Int!) Bool {
	return value.is_some()
}
// expect-error: MS2001 4:18 unknown or ambiguous member is_some on Int!; available: and_then, err, get, get_or, get_or_else, into_err, is_error, is_ok, map, map_error, or_else, to_optional

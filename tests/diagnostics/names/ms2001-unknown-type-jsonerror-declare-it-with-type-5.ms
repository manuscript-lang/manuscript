// conform: tags=diagnostics
// conform: phase=check
fn wrong(value &Error) JsonError {
	return value
}
// expect-error: MS2001 3:24 unknown type JsonError; run 'ms search JsonError' to look up standard or project types

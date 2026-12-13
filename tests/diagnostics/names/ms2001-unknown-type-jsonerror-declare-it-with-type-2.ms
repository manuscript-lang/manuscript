// conform: tags=diagnostics
// conform: phase=check
fn wrong() JsonError {
	return JsonError.PermissionDenied
}
// expect-error: MS2001 3:12 unknown type JsonError; run 'ms search JsonError' to look up standard or project types
// expect-error: MS2001 4:12 unknown binding JsonError; run 'ms search JsonError' to look up stdlib or project symbols

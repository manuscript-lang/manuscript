// conform: tags=diagnostics
// conform: phase=check
fn wrong() JsonError {
	return JsonError.PermissionDenied
}
// expect-error: MS2001 3:12 unknown type JsonError
// expect-error: MS2001 4:12 unknown binding JsonError

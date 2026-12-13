// conform: tags=diagnostics
// conform: phase=check
fn wrong(operation fn() JsonError) fn() Error {
	return operation
}
// expect-error: MS2001 3:25 unknown type JsonError; run 'ms search JsonError' to look up standard or project types

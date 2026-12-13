// conform: tags=diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/checker/bound_recovery_test.go:44 checkInvalidBounds
fn unknown[T Missing](value &T) Void => return
// expect-error: MS2001 4:14 unknown type Missing; run 'ms search Missing' to look up standard or project types

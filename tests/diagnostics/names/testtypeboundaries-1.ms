// conform: tags=diagnostics,formatter,generics,tier-core
// conform: phase=check,parse
// conform: origin=pkg/build/compiler_test.go:653 TestTypeBoundaries
fn old[T MissingBound](value &T) T {
	return value
}
// expect-error: MS2001 4:10 unknown type MissingBound; run 'ms search MissingBound' to look up standard or project types

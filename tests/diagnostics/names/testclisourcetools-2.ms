// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/e2e_test.go:363 TestCLISourceTools
fn wrong() Int {
	return missing
}
// expect-error: MS2001 5:12 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols

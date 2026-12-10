// conform: tags=diagnostics,formatter,match,tier-core,try-result
// conform: phase=check,parse
// conform: origin=pkg/tooling/optional_match_lint_test.go:17 TestNullableMatchLint
fn use(value &Int!) Int {
	return match value {
		ok(n) => n
		error(_) => 0
	}
}
// expect-exit: 0

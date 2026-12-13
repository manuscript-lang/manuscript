// conform: tags=diagnostics,formatter,testing,tier-core
// conform: phase=check,parse
// conform: origin=tests/e2e/cli_json_test.go:127 TestCLITestJSONEmptyCompileErrorAndTimeout
test "bad" {
	x := unknown_name
}
// expect-error: MS2001 5:10 unknown binding unknown_name; run 'ms search unknown_name' to look up stdlib or project symbols

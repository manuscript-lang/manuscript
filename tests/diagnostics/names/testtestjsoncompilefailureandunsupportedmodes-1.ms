// conform: tags=diagnostics,formatter,testing,tier-core
// conform: phase=check,parse
// conform: origin=internal/cli/test_result_test.go:83 TestTestJSONCompileFailureAndUnsupportedModes
test "broken" {
	x := unknown_name
}
// expect-error: MS2001 5:10 unknown binding unknown_name; run 'ms search unknown_name' to look up stdlib or project symbols

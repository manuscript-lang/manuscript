// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=internal/cli/cli_test.go:152 TestStructuredDiagnosticsAndFailedEmit
fn value() Int {
	return unknown
}
// expect-error: MS2001 5:12 unknown binding unknown; run 'ms search unknown' to look up stdlib or project symbols

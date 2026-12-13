// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/lsp/features_test.go:99 TestWorkspaceAutoImportAndSymbolSearch
fn answer() Int {
	return mul
}
// expect-error: MS2001 5:12 unknown binding mul; run 'ms search mul' to look up stdlib or project symbols

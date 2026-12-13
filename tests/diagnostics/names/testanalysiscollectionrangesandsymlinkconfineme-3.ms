// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=internal/cli/analysis_test.go:206 TestAnalysisCollectionRangesAndSymlinkConfinement
export fn value() Int {
	return missing
}
// expect-error: MS2001 5:12 unknown binding missing; run 'ms search missing' to look up stdlib or project symbols

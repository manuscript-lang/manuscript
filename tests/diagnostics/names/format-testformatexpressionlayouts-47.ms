// conform: tags=diagnostics,formatter,strings,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:353 TestFormatExpressionLayouts
fn work() String {
	return incoming_request_payload.normalize_whitespace().replace(
		old: legacy_separator, new: current_separator
	).trim()
}
// expect-error: MS2001 5:12 unknown binding incoming_request_payload; run 'ms search incoming_request_payload' to look up stdlib or project symbols

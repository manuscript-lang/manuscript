// conform: tags=diagnostics
// conform: phase=check
fn work() String {
	return incoming_request_payload.normalize_whitespace().replace(
		old: legacy_separator,
		new: current_separator,
	).trim()
}
// expect-error: MS2001 4:12 unknown binding incoming_request_payload; run 'ms search incoming_request_payload' to look up stdlib or project symbols

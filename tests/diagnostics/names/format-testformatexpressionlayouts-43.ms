// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:327 TestFormatExpressionLayouts
fn work() Bool {
	return (
		account_is_active and payment_is_allowed and remaining_balance > minimum_balance
	)
}
// expect-error: MS2001 6:9 unknown binding account_is_active; run 'ms search account_is_active' to look up stdlib or project symbols
// expect-error: MS2001 6:31 unknown binding payment_is_allowed; run 'ms search payment_is_allowed' to look up stdlib or project symbols
// expect-error: MS2001 6:54 unknown binding remaining_balance; run 'ms search remaining_balance' to look up stdlib or project symbols
// expect-error: MS2001 6:74 unknown binding minimum_balance; run 'ms search minimum_balance' to look up stdlib or project symbols

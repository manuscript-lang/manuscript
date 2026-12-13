// conform: tags=diagnostics,tier-core
// conform: phase=check
// conform: origin=pkg/tooling/format/format_layout_test.go:330 TestFormatExpressionLayouts
fn work() Bool {
	return (
		account_is_active
		and payment_is_allowed
		and remaining_balance > minimum_balance
	)
}
// expect-error: MS2001 6:9 unknown binding account_is_active
// expect-error: MS2001 7:13 unknown binding payment_is_allowed
// expect-error: MS2001 8:13 unknown binding remaining_balance
// expect-error: MS2001 8:33 unknown binding minimum_balance

// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:90 TestFormatExpressionLayouts
fn work(
	balance Int = initial_account_balance
	+ pending_deposit_total * applicable_exchange_rate
	- pending_withdrawal_total
) Int {
	return balance
}
// expect-error: MS2001 5:19 unknown binding initial_account_balance
// expect-error: MS2001 6:7 unknown binding pending_deposit_total
// expect-error: MS2001 6:31 unknown binding applicable_exchange_rate
// expect-error: MS2001 7:7 unknown binding pending_withdrawal_total

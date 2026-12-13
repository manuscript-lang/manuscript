// conform: tags=diagnostics,formatter,tier-core
// conform: phase=check,parse
// conform: origin=pkg/tooling/format/format_layout_test.go:103 TestFormatExpressionLayouts
fn work() Void {
	values := {
		"balance": initial_account_balance
		+ pending_deposit_total * applicable_exchange_rate
		- pending_withdrawal_total
	}
}
// expect-error: MS2001 6:20 unknown binding initial_account_balance; run 'ms search initial_account_balance' to look up stdlib or project symbols
// expect-error: MS2001 7:11 unknown binding pending_deposit_total; run 'ms search pending_deposit_total' to look up stdlib or project symbols
// expect-error: MS2001 7:35 unknown binding applicable_exchange_rate; run 'ms search applicable_exchange_rate' to look up stdlib or project symbols
// expect-error: MS2001 8:11 unknown binding pending_withdrawal_total; run 'ms search pending_withdrawal_total' to look up stdlib or project symbols

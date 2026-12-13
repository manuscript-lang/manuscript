// conform: tags=diagnostics
// conform: phase=check
fn work() Void {
	values := [
		initial_account_balance
		+ pending_deposit_total * applicable_exchange_rate
		- pending_withdrawal_total,
		0,
	]
}
// expect-error: MS2001 5:9 unknown binding initial_account_balance
// expect-error: MS2001 6:11 unknown binding pending_deposit_total
// expect-error: MS2001 6:35 unknown binding applicable_exchange_rate
// expect-error: MS2001 7:11 unknown binding pending_withdrawal_total

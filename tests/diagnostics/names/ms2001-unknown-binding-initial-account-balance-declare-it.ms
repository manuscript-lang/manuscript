// conform: tags=diagnostics
// conform: phase=check
fn work(
	balance Int = initial_account_balance
	+ pending_deposit_total * applicable_exchange_rate
	- pending_withdrawal_total
) Int {
	return balance
}
// expect-error: MS2001 4:19 unknown binding initial_account_balance
// expect-error: MS2001 5:7 unknown binding pending_deposit_total
// expect-error: MS2001 5:31 unknown binding applicable_exchange_rate
// expect-error: MS2001 6:7 unknown binding pending_withdrawal_total

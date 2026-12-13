// conform: tags=diagnostics
// conform: phase=check
fn work(
	balance Int = initial_account_balance
	+ pending_deposit_total * applicable_exchange_rate
	- pending_withdrawal_total
) Int {
	return balance
}
// expect-error: MS2001 4:19 unknown binding initial_account_balance; run 'ms search initial_account_balance' to look up stdlib or project symbols
// expect-error: MS2001 5:7 unknown binding pending_deposit_total; run 'ms search pending_deposit_total' to look up stdlib or project symbols
// expect-error: MS2001 5:31 unknown binding applicable_exchange_rate; run 'ms search applicable_exchange_rate' to look up stdlib or project symbols
// expect-error: MS2001 6:7 unknown binding pending_withdrawal_total; run 'ms search pending_withdrawal_total' to look up stdlib or project symbols

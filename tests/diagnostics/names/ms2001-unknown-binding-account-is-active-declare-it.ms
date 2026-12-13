// conform: tags=diagnostics
// conform: phase=check
fn work() Bool {
	return (
		account_is_active
		and payment_is_allowed
		and remaining_balance > minimum_balance
	)
}
// expect-error: MS2001 5:9 unknown binding account_is_active; run 'ms search account_is_active' to look up stdlib or project symbols
// expect-error: MS2001 6:13 unknown binding payment_is_allowed; run 'ms search payment_is_allowed' to look up stdlib or project symbols
// expect-error: MS2001 7:13 unknown binding remaining_balance; run 'ms search remaining_balance' to look up stdlib or project symbols
// expect-error: MS2001 7:33 unknown binding minimum_balance; run 'ms search minimum_balance' to look up stdlib or project symbols

// conform: tags=formatter,parser
// conform: phase=parse
type Account {
	owner Int
	balance Int
	limit Int
	frozen Bool
}

fn open_account(owner Int, balance Int, limit Int, frozen Bool) Account! {
	return ok(
		Account(
			owner: owner,
			balance: balance,
			limit: limit,
			frozen: frozen,
		)
	)
}

fn clamp_balance(value, low, high Int) Int {
	if value.compare(
		low
	) < 0 { return low }
	if value.compare(high) > 0 { return high }
	return value
}

fn tagged(names List[String]) List[String] {
	return names.filter(name => name.starts_with("t")).concat(names.reversed().map(name => name.clone()))
}

fn audit(account Account, names List[String]) Int {
	if names.any(name => name.length() == account.owner) { return account.balance + account.limit + names.length() }
	return 0
}

fn total(account Account) Int {
	return (
		account.balance
		.to_string()
		.length()
	)
}

fn describe(first_amount, second_amount, third_amount, fourth_amount, fifth_amount Int) String {
	return f"{first_amount} {second_amount} {third_amount} {fourth_amount} {fifth_amount}"
}

fn summary(account Account) String! {
	return ok(
		describe(
			account.balance + account.limit,
			account.balance - account.limit,
			account.limit * 2,
			account.owner,
			account.balance,
		)
	)
}

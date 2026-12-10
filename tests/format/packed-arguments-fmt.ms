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

fn tagged(names &List[String]) List[String] {
	return names.filter(name => name.starts_with("t")).concat(names.reversed().map(name => name.clone()))
}

fn audit(account &Account, names &List[String]) Int {
	if names.any(name => name.length() == account.owner) { return account.balance + account.limit + names.length() }
	return 0
}

fn total(account &Account) UInt {
	return (
		account.balance
		.to_string()
		.length()
	)
}

fn describe(first_amount, second_amount, third_amount, fourth_amount, fifth_amount Int) String {
	return f"{first_amount} {second_amount} {third_amount} {fourth_amount} {fifth_amount}"
}

fn summary(account &Account) String! {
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
// expect-format: rewritten
// expect-formatted: type Account {
// expect-formatted: \towner, balance, limit Int
// expect-formatted: \tfrozen Bool
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn open_account(owner, balance, limit Int, frozen Bool) Account! {
// expect-formatted: \treturn ok(Account(owner: owner, balance: balance, limit: limit, frozen: frozen))
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn clamp_balance(value, low, high Int) Int {
// expect-formatted: \tif value.compare(low) < 0 { return low }
// expect-formatted: \tif value.compare(high) > 0 { return high }
// expect-formatted:
// expect-formatted: \treturn value
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn tagged(names &List[String]) List[String] {
// expect-formatted: \treturn names.filter(name => name.starts_with("t")).concat(
// expect-formatted: \t\tnames.reversed().map(name => name.clone())
// expect-formatted: \t)
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn audit(account &Account, names &List[String]) Int {
// expect-formatted: \tif names.any(name => name.length() == account.owner) {
// expect-formatted: \t\treturn account.balance + account.limit + names.length()
// expect-formatted: \t}
// expect-formatted: \treturn 0
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn total(account &Account) UInt {
// expect-formatted: \treturn account.balance.to_string().length()
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn describe(
// expect-formatted: \tfirst_amount, second_amount, third_amount, fourth_amount, fifth_amount Int
// expect-formatted: ) String {
// expect-formatted: \treturn f"{first_amount} {second_amount} {third_amount} {fourth_amount} {fifth_amount}"
// expect-formatted: }
// expect-formatted:
// expect-formatted: fn summary(account &Account) String! {
// expect-formatted: \treturn ok(describe(
// expect-formatted: \t\taccount.balance + account.limit, account.balance - account.limit,
// expect-formatted: \t\taccount.limit * 2, account.owner, account.balance
// expect-formatted: \t))
// expect-formatted: }

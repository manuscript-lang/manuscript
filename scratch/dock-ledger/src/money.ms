// Cents are the only money unit. A displayed dollar amount is formatting, not storage.

export max_cents Int := 2000000000
// 8.8 percent, in thousandths of the amount. Half-up: 500 thousandths rounds away from
// zero.
export tax_per_mille Int := 88

export fn invalid_money(text String) Error {
	return Error(f"invalid money {text}", kind: "EINVAL")
}

// Accepts `45`, `45.5`, `45.50`, and an optional leading `$`. Rejects signs and extra
// fractions.
export fn parse_money(text String) Int! {
	var body = text.trim().clone()
	if body.starts_with("$") {
		body = body.view(1, body.length()).trim().clone()
	}
	if body.is_empty() or body.starts_with("-") or body.starts_with("+") {
		return error(invalid_money(text))
	}

	var whole = body.clone()
	var frac = "00"
	cut := body.split_once(".")

	if cut != null {
		whole = cut.before.clone()
		frac = cut.after.clone()
		if frac.length() == 1 {
			frac = f"{frac}0"
		}
		if frac.length() != 2 or frac.contains(".") {
			return error(invalid_money(text))
		}
	}

	if whole.is_empty() {
		whole = "0"
	}

	dollars := ok_or(whole.parse_int(), invalid_money(text))?
	cents := ok_or(frac.parse_int(), invalid_money(text))?
	if dollars < 0 or cents < 0 or cents > 99 {
		return error(invalid_money(text))
	}
	if dollars > max_cents / 100 {
		return error(Error("money overflowed", kind: "EOVERFLOW"))
	}

	return ok(dollars * 100 + cents)
}

fn two_digits(n Int) String {
	if n < 10 {
		return f"0{n}"
	}
	return f"{n}"
}

// `$12.50`. Negative amounts keep the sign in front of the dollar mark.
export fn format_money(cents Int) String {
	var sign = ""
	var amount = cents

	if amount < 0 {
		sign = "-"
		amount = 0 - amount
	}

	return f"{sign}${amount / 100}.{two_digits(amount % 100)}"
}

// `12.50`, the ledger's on-disk rate. No dollar sign, so a line stays comma-separated.
export fn format_rate(cents Int) String {
	var amount = cents
	if amount < 0 {
		amount = 0 - amount
	}
	return f"{amount / 100}.{two_digits(amount % 100)}"
}

export fn add_cents(left, right Int) Int! {
	if right > 0 and left > max_cents - right {
		return error(Error("total overflowed", kind: "EOVERFLOW"))
	}
	if right < 0 and left < 0 - max_cents - right {
		return error(Error("total overflowed", kind: "EOVERFLOW"))
	}

	return ok(left + right)
}

// Tax on `cents`, rounded half-up, added to the amount. Zero and negative amounts are
// unchanged.
export fn apply_tax(cents Int) Int {
	if cents <= 0 {
		return cents
	}

	tax := (cents * tax_per_mille + 500) / 1000
	return cents + tax
}

import expect_equal from "@std/test/test.ms"

test "parse and format a dollar amount" {
	expect_equal(parse_money("45.00")?, 4500)?
	expect_equal(parse_money("$45.5")?, 4550)?
	expect_equal(format_money(4500), "$45.00")?
	expect_equal(format_rate(4550), "45.50")?
}

test "reject a third decimal and a sign" {
	expect_equal(parse_money("1.234").is_error(), true)?
	expect_equal(parse_money("-1.00").is_error(), true)?
}

test "tax rounds half up" {
	expect_equal(apply_tax(1000), 1088)?
	expect_equal(apply_tax(6), 7)?
}

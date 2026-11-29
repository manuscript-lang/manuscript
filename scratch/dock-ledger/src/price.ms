import (
	promise, wait_all from "@std/concurrency/promise.ms",

	add_cents, apply_tax from "./money.ms",
	Stay, long_stay_nights, validate_stay from "./stay.ms",
)

// Ten percent off the pretax subtotal once the stay is longer than `long_stay_nights`.
fn long_stay_discount(subtotal, nights Int) Int {
	if nights <= long_stay_nights {
		return subtotal
	}
	return subtotal - subtotal / 10
}

fn nightly_total(stay Stay) Int! {
	if stay.rate_cents > 0 and stay.nights > 2000000000 / stay.rate_cents {
		return error(Error("subtotal overflowed", kind: "EOVERFLOW"))
	}
	return ok(stay.nights * stay.rate_cents)
}

// Pretax subtotal, then the long-stay discount, then tax. Validation failures stay
// errors.
export fn quote(stay Stay) Int! {
	validate_stay(stay)?

	subtotal := long_stay_discount(nightly_total(stay)?, stay.nights)
	return ok(apply_tax(subtotal))
}

fn quote_sum(stays List[Stay]) Int! {
	var total = 0
	for stay in stays {
		total = add_cents(total, quote(stay)?)?
	}
	return ok(total)
}

// Stays under four are quoted on this thread. Larger ledgers split in half and run at
// once.
export fn quote_batch(stays List[Stay]) Int! {
	if stays.length() < 4 {
		return quote_sum(stays)
	}

	mid := stays.length() / 2
	left := stays.slice(0, mid)?
	right := stays.slice(mid, stays.length())?
	first := promise(() => quote_sum(left))
	second := promise(() => quote_sum(right))
	parts := wait_all([first, second])?
	return add_cents(parts[0], parts[1])
}

export fn pretax(stay Stay) Int! {
	validate_stay(stay)?
	return ok(long_stay_discount(nightly_total(stay)?, stay.nights))
}

import expect_equal from "@std/test/test.ms"

fn sample(nights, rate Int) Stay {
	return Stay(boat: "Ada", slip: "A1", nights: nights, rate_cents: rate, note: "")
}

test "three nights are taxed and not discounted" {
	// 3 * 4500 = 13500; tax 8.8% = 1188; total 14688.
	expect_equal(quote(sample(3, 4500))?, 14688)?
}

test "eight nights take ten percent off before tax" {
	// 8 * 4500 = 36000; minus 3600 = 32400; tax 2851; total 35251.
	expect_equal(quote(sample(8, 4500))?, 35251)?
	expect_equal(pretax(sample(8, 4500))?, 32400)?
}

test "a batch matches the sum of its quotes" {
	stays := [sample(1, 1000), sample(2, 1000), sample(3, 1000), sample(1, 2000)]
	var folded = 0
	for stay in stays {
		folded = add_cents(folded, quote(stay)?)?
	}
	expect_equal(quote_batch(stays)?, folded)?
}

// One boat's stay. `rate_cents` is the nightly rate before discount and tax.

export type Stay {
	boat, slip String
	nights, rate_cents Int
	note String
}

export max_nights Int := 28
export max_rate_cents Int := 50000
export long_stay_nights Int := 7

export fn stay_error(message String) Error {
	return Error(message.clone(), kind: "EINVAL")
}

export fn validate_stay(stay Stay) Void! {
	if stay.boat.is_empty() or stay.boat.contains(",") or stay.boat.contains("\n") {
		return error(stay_error("boat name is empty or contains a comma"))
	}
	if not known_slip(stay.slip) {
		return error(stay_error(f"unknown slip {stay.slip}"))
	}
	if stay.nights < 1 or stay.nights > max_nights {
		return error(stay_error(f"nights must be 1..{max_nights}"))
	}
	if stay.rate_cents <= 0 or stay.rate_cents > max_rate_cents {
		return error(stay_error("nightly rate is out of range"))
	}
	if stay.note.contains(",") or stay.note.contains("\n") {
		return error(stay_error("note contains a comma or a newline"))
	}

	return ok()
}

// The marina's slips. A line that names anything else is a data error, not a new berth.
fn slips() List[String] {
	return ["A1", "A2", "B1", "B2", "C4"]
}

export fn known_slip(id String) Bool {
	return slips().any(slip => slip == id)
}

export fn describe(stay Stay) String {
	var note = stay.note.clone()
	if note.is_empty() {
		note = "no note"
	}
	return f"{stay.boat} in {stay.slip} for {stay.nights} nights ({note})"
}

import expect_equal from "@std/test/test.ms"

test "a known slip passes and an unknown slip fails" {
	ok_stay := Stay(boat: "Ada", slip: "A1", nights: 2, rate_cents: 4500, note: "")
	expect_equal(validate_stay(ok_stay).is_error(), false)?

	bad := Stay(boat: "Ada", slip: "Z9", nights: 2, rate_cents: 4500, note: "")
	expect_equal(validate_stay(bad).is_error(), true)?
}

import (
	format_rate, parse_money from "./money.ms",
	Stay, describe, validate_stay from "./stay.ms",
)

// A ledger line is `boat,slip,nights,rate[,note]`. `rate` is dollars (`45` or `45.50`).
// Blank lines and lines starting with `#` are comments, not stays.

export fn parse_line(line String) Stay! {
	text := line.trim().clone()
	parts := text.split(",")
	if parts.length() < 4 or parts.length() > 5 {
		return error(
			Error(
				f"expected boat,slip,nights,rate[,note]: {text}",
				kind: "EBADMSG",
			)
		)
	}

	boat := parts[0].trim().clone()
	slip := parts[1].trim().clone()
	nights := ok_or(
		parts[2].trim().parse_int(),
		Error(f"nights are not an integer: {text}", kind: "EBADMSG"),
	)?
	rate := parse_money(parts[3].trim().clone())?
	note := if parts.length() == 5 { parts[4].trim().clone() } else { "" }
	stay := Stay(boat: boat, slip: slip, nights: nights, rate_cents: rate, note: note)
	validate_stay(stay)?
	return ok(stay)
}

export fn parse_ledger(text String) List[Stay]! {
	var stays = List[Stay]()
	var line_no = 0

	for line in text.lines() {
		line_no += 1

		trimmed := line.trim().clone()
		if trimmed.is_empty() or trimmed.starts_with("#") {
			continue
		}

		parsed := parse_line(trimmed)
		if parsed.is_error() {
			return error(
				Error(
					f"line {line_no}: {parsed.err().message}",
					kind: "EBADMSG",
				)
			)
		}

		stays.append(parsed.get())
	}

	return ok(stays)
}

export fn render_stay(stay Stay) String {
	base := f"{stay.boat},{stay.slip},{stay.nights},{format_rate(stay.rate_cents)}"
	if stay.note.is_empty() {
		return base
	}

	return f"{base},{stay.note}"
}

export fn render_ledger(stays List[Stay]) String {
	var out = ""
	for stay in stays {
		out = f"{out}{render_stay(stay)}\n"
	}
	return out
}

export fn summary(stays List[Stay]) String {
	if stays.is_empty() {
		return "no stays"
	}

	var out = ""
	for stay in stays {
		out = f"{out}{describe(stay)}\n"
	}
	return out
}

import expect_equal from "@std/test/test.ms"

test "parse a stay and round-trip it" {
	stay := parse_line("Ada, A1, 3, 45.00, spring")?
	expect_equal(stay.boat, "Ada")?
	expect_equal(stay.nights, 3)?
	expect_equal(stay.rate_cents, 4500)?
	expect_equal(render_stay(stay), "Ada,A1,3,45.00,spring")?
}

test "comments and blank lines are skipped" {
	text := "# header\n\nAda,A1,1,10.00\n"
	stays := parse_ledger(text)?
	expect_equal(stays.length(), 1)?
}

test "a bad line names its number" {
	parsed := parse_ledger("Ada,A1,1,10.00\nnope\n")
	expect_equal(parsed.is_error(), true)?
	expect_equal(parsed.err().message.starts_with("line 2:"), true)?
}

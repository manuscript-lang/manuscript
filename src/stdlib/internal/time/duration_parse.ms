import (
	Bytes from "@std/bytes.ms",

	invalid_data, out_of_range from "@std/internal/runtime/errors.ms",
)

// A cursor over duration text. `total` is accumulated negatively because the minimum
// duration has no positive counterpart, and stays within `limit`; `overflow` is set
// once a component does not fit, after which only the syntax is checked.
type DurationScan {
	data Bytes
	pos UInt
	limit, total Int
	overflow Bool
}

// The byte at `at`, or -1 past the end.
fn DurationScan.byte_at(at UInt) Int {
	if at < self.data.length() { return self.data.get(at).to_int() }
	return -1
}

fn var DurationScan.skip_digits() Void {
	while true {
		digit := self.byte_at(self.pos) - 48
		if digit < 0 or digit > 9 { break }

		self.pos += 1
	}
}

// Reads a run of digits as a negative number, flagging an overflow.
fn var DurationScan.whole_digits() Int {
	var whole = 0

	while true {
		digit := self.byte_at(self.pos) - 48
		if digit < 0 or digit > 9 { break }

		if not self.overflow {
			if (
				whole < -922337203685477580
				or (whole == -922337203685477580 and digit > 8)
			) {
				self.overflow = true
			} else {
				whole = whole * 10 - digit
			}
		}

		self.pos += 1
	}

	return whole
}

// The scale of the unit after `m`: `ms` is milliseconds, a lone `m` minutes.
fn var DurationScan.minute_scale() Int {
	if self.byte_at(self.pos) == 115 {
		self.pos += 1
		return 1000000
	}

	return 60000000000
}

// The scale of the `ns` and `us` units, whose first byte was read as `suffix`.
fn var DurationScan.ascii_scale(suffix Int) Int! {
	if self.byte_at(self.pos) != 115 { return error(invalid_data()) }

	self.pos += 1
	return ok(if suffix == 110 { 1 } else { 1000 })
}

// The scale of the `µs` and `μs` units, whose first byte was read as `suffix`.
fn var DurationScan.micro_scale(suffix Int) Int! {
	second := if suffix == 194 { 181 } else { 188 }
	if self.byte_at(self.pos) != second or self.byte_at(self.pos + 1) != 115 {
		return error(invalid_data())
	}

	self.pos += 2
	return ok(1000)
}

// Reads a unit and returns how many nanoseconds one of it holds.
fn var DurationScan.read_unit() Int! {
	suffix := self.byte_at(self.pos)
	if suffix < 0 { return error(invalid_data()) }

	self.pos += 1
	if suffix == 104 { return ok(3600000000000) }
	if suffix == 115 { return ok(1000000000) }
	if suffix == 109 { return ok(self.minute_scale()) }
	if suffix == 110 or suffix == 117 { return self.ascii_scale(suffix) }
	if suffix == 194 or suffix == 206 { return self.micro_scale(suffix) }

	return error(invalid_data())
}

// Reverse decimal evaluation gives floor(fraction * scale) exactly for arbitrarily many
// digits. Each intermediate is less than 10 * scale.
fn DurationScan.fraction_of(start, end UInt, scale Int) Int {
	var fraction = 0
	var cursor = end

	while cursor > start {
		cursor -= 1
		fraction = ((self.data.get(cursor).to_int() - 48) * scale + fraction) / 10
	}

	return fraction
}

// Adds one component to the total, or flags an overflow.
fn var DurationScan.add_component(
	whole, scale Int, fraction_start, fraction_end UInt
) Void {
	if self.overflow { return }

	if whole < self.limit / scale {
		self.overflow = true
		return
	}

	integral := whole * scale

	if self.total < self.limit - integral {
		self.overflow = true
		return
	}

	self.total += integral

	fraction := self.fraction_of(fraction_start, fraction_end, scale)

	if self.total < self.limit + fraction {
		self.overflow = true
	} else {
		self.total -= fraction
	}
}

// Reads one `digits[.digits]unit` component.
fn var DurationScan.component() Void! {
	start := self.pos
	whole := self.whole_digits()
	has_whole := self.pos > start
	var fraction_start = self.pos

	if self.byte_at(self.pos) == 46 {
		self.pos += 1
		fraction_start = self.pos
		self.skip_digits()
	}

	fraction_end := self.pos
	if not has_whole and fraction_start == fraction_end { return error(invalid_data()) }

	scale := self.read_unit()?
	self.add_component(whole, scale, fraction_start, fraction_end)
}

// The nanoseconds a duration text such as `1h30m` or `-250ms` holds. Malformed text is
// `EBADMSG`, a value outside the `Int` range `ERANGE`.
// Where the components of duration text start, after an optional sign; text with no
// components is invalid.
fn digits_start(data &Bytes) UInt! {
	if data.is_empty() { return error(invalid_data()) }

	first := data.get(0).to_int()
	pos UInt := if first == 45 or first == 43 { 1 } else { 0 }
	if pos == data.length() { return error(invalid_data()) }

	return ok(pos)
}

export fn parse_duration_nanos(text &String) Int! {
	data := text.to_bytes()
	size := data.length()
	pos := digits_start(data)?
	negative := data.get(0).to_int() == 45
	if size - pos == 1 and data.get(pos).to_int() == 48 { return ok(0) }

	limit := if negative { -9223372036854775807 - 1 } else { -9223372036854775807 }
	var scan = DurationScan(
		data: data, pos: pos, limit: limit, total: 0, overflow: false
	)
	while scan.pos < size {
		scan.component()?
	}
	if scan.overflow { return error(out_of_range()) }

	return ok(if negative { scan.total } else { -scan.total })
}

import (
	Bytes from "@std/bytes.ms",

	invalid_data, out_of_range from "@std/internal/runtime/errors.ms",
	ByteCursor from "@std/internal/text/cursor.ms",
)

type DurationUnit {
	text String
	scale Int
}

// Longest matching prefixes first (`ms` before `m`).
DURATION_UNITS List[DurationUnit] := [
	DurationUnit("ns", 1), DurationUnit("us", 1000), DurationUnit("µs", 1000),
	DurationUnit("μs", 1000), DurationUnit("ms", 1000000),
	DurationUnit("s", 1000000000), DurationUnit("m", 60000000000),
	DurationUnit("h", 3600000000000)
]

// A cursor over duration text. `total` is accumulated negatively because the minimum
// duration has no positive counterpart, and stays within `limit`; `overflow` is set
// once a component does not fit, after which only the syntax is checked.
type DurationScan {
	cur ByteCursor
	limit, total Int
	overflow Bool
}

// Reads a run of digits as a negative number, flagging an overflow.
fn var DurationScan.whole_digits() Int {
	var whole = 0

	while true {
		b := self.cur.peek()
		if b == null or b < b'0' or b > b'9' { break }

		digit := (b - b'0').to_int()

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

		self.cur.at += 1
	}

	return whole
}

// Reads a unit and returns how many nanoseconds one of it holds.
fn var DurationScan.read_unit() Int! {
	rest := self.cur.raw.view(self.cur.at, self.cur.raw.length())

	for u in DURATION_UNITS {
		ub := u.text.view_bytes()

		if rest.starts_with(ub) {
			self.cur.at += ub.length()
			return ok(u.scale)
		}
	}

	return error(invalid_data())
}

// Reverse decimal evaluation gives floor(fraction * scale) exactly for arbitrarily many
// digits. Each intermediate is less than 10 * scale.
fn DurationScan.fraction_of(start, end UInt, scale Int) Int {
	var fraction = 0
	var cursor = end

	while cursor > start {
		cursor -= 1
		fraction = ((self.cur.raw.get(cursor) - b'0').to_int() * scale + fraction) / 10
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
	start := self.cur.at
	whole := self.whole_digits()
	has_whole := self.cur.at > start
	var fraction_start = self.cur.at

	if self.cur.eat(b'.') {
		fraction_start = self.cur.at
		self.cur.skip_digits()
	}

	fraction_end := self.cur.at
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

	first := data.get(0)
	pos UInt := if first == b'-' or first == b'+' { 1 } else { 0 }
	if pos == data.length() { return error(invalid_data()) }

	return ok(pos)
}

export fn parse_duration_nanos(text &String) Int! {
	data := text.view_bytes()
	size := data.length()
	pos := digits_start(data)?
	negative := data.get(0) == b'-'
	if size - pos == 1 and data.get(pos) == b'0' { return ok(0) }

	limit := if negative { -9223372036854775807 - 1 } else { -9223372036854775807 }
	var scan = DurationScan(
		cur: ByteCursor(raw: data, at: pos), limit: limit, total: 0, overflow: false
	)
	while not scan.cur.done() {
		scan.component()?
	}
	if scan.overflow { return error(out_of_range()) }

	return ok(if negative { scan.total } else { -scan.total })
}

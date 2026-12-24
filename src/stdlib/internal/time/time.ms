// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	panic from "@std/core.ms",
	is_valid from "@std/data/utf8.ms",
	max_int, min_int from "@std/math/math.ms",
	Date, Instant, Timestamp from "@std/time.ms",

	msrt_tzdata_bytes from "@std/internal/abi/process.ms",
	invalid_data, out_of_range from "@std/internal/runtime/errors.ms",
	ByteCursor, ascii_digit, decimal_value from "@std/internal/text/ascii.ms",
	floor_div, floor_mod from "@std/internal/time/clock.ms",
	sys_env_tz, sys_localtime_link, sys_windows_zone from "@std/internal/time/sys.ms",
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

MIN_SECONDS := -62135596800
MAX_SECONDS := 253402300799
SECONDS_PER_DAY := 86400
NANOS_PER_SECOND := 1000000000
DAYS_PER_ERA := 146097
DAYS_FROM_YEAR_0000_TO_1970 := 719468
THURSDAY := 4
ZONE_NAME_MAX UInt := 4096

fn overflow_fault(op_name, left_label, right_label &String, left, right Int) Void {
	scale := right_label == "factor" or right_label == "divisor"
	unit := if scale { "" } else { " (nanoseconds)" }
	panic(
		f"{op_name}: overflow; found {left_label} (nanoseconds) {left} and {right_label}{unit} {right}; result nanoseconds must be between {min_int} and {max_int}"
	)
}

fn range_fault(operation &String, value Int) Void {
	panic(
		f"{operation}: value (nanoseconds) must be between -9223372036854775807 and {max_int}, found {value}"
	)
}

fn checked_add(op_name, left_label, right_label &String, left, right Int) Int {
	if (
		(right > 0 and left > max_int - right) or (right < 0 and left < min_int - right)
	) {
		overflow_fault(op_name, left_label, right_label, left, right)
		return 0
	}

	return left + right
}

fn checked_subtract(op_name, left_label, right_label &String, left, right Int) Int {
	if (
		(right < 0 and left > max_int + right) or (right > 0 and left < min_int + right)
	) {
		overflow_fault(op_name, left_label, right_label, left, right)
		return 0
	}

	return left - right
}

export fn time_duration_add(left, other Int) Int {
	return checked_add("Duration.add", "value", "other", left, other)
}

export fn time_duration_subtract(left, other Int) Int {
	return checked_subtract("Duration.subtract", "value", "other", left, other)
}

export fn time_duration_multiply(value, factor Int) Int {
	if value == 0 or factor == 0 { return 0 }

	var over = false

	if value > 0 and factor > 0 {
		over = value > max_int / factor
	} else if value > 0 and factor < 0 {
		over = factor < min_int / value
	} else if value < 0 and factor > 0 {
		over = value < min_int / factor
	} else {
		over = factor < max_int / value
	}

	if over {
		overflow_fault("Duration.multiply", "value", "factor", value, factor)
		return 0
	}

	return value * factor
}

export fn time_duration_divide(value, divisor Int) Int {
	if divisor == 0 {
		panic("Duration.divide: division by zero; divisor must be nonzero, found 0")
	}

	if value == min_int and divisor == -1 {
		overflow_fault("Duration.divide", "value", "divisor", value, divisor)
		return 0
	}

	return value / divisor
}

export fn time_duration_negate(value Int) Int {
	if value == min_int {
		range_fault("Duration.negate", value)
		return 0
	}

	return -value
}

export fn time_duration_abs(value Int) Int {
	if value == min_int {
		range_fault("Duration.abs", value)
		return 0
	}

	return if value < 0 { -value } else { value }
}

export fn time_instant_shift(value &Instant, duration Int) Instant {
	tick := checked_add("Instant.shift", "value", "duration", value.tick, duration)
	return Instant(tick: tick)
}

export fn time_instant_difference(left, other &Instant) Int {
	return checked_subtract(
		"Instant.difference", "value", "other", left.tick, other.tick
	)
}

// ---- civil calendar math (Howard Hinnant) ----

export fn is_leap(year Int) Bool {
	return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)
}

export fn days_in_month(year, month Int) Int {
	if month == 2 { return if is_leap(year) { 29 } else { 28 } }
	if month == 4 or month == 6 or month == 9 or month == 11 { return 30 }

	return 31
}

export fn days_from_civil(year, month, day Int) Int {
	y := if month <= 2 { year - 1 } else { year }
	era := floor_div(y, 400)
	yoe := y - era * 400
	mp := (month + 9) % 12
	doy := (153 * mp + 2) / 5 + day - 1
	doe := yoe * 365 + yoe / 4 - yoe / 100 + doy
	return era * DAYS_PER_ERA + doe - DAYS_FROM_YEAR_0000_TO_1970
}

type Civil {
	year, month, day, hour, minute, second, nanosecond, weekday, day_of_year Int
}

// The date of a day count since 1970-01-01, by the era-based civil calendar
// algorithm (the inverse of `days_from_civil`).
export fn date_from_days(days Int) LocalFields {
	z := days + DAYS_FROM_YEAR_0000_TO_1970
	era := floor_div(z, DAYS_PER_ERA)
	doe := z - era * DAYS_PER_ERA
	yoe := (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365
	doy := doe - (365 * yoe + yoe / 4 - yoe / 100)
	mp := (5 * doy + 2) / 153
	month := if mp < 10 { mp + 3 } else { mp - 9 }
	year := yoe + era * 400 + (if month <= 2 { 1 } else { 0 })
	return LocalFields(year: year, month: month, day: doy - (153 * mp + 2) / 5 + 1)
}

fn civil_of(local_seconds, nanosecond Int) Civil {
	days := floor_div(local_seconds, SECONDS_PER_DAY)
	rest := floor_mod(local_seconds, SECONDS_PER_DAY)
	date := date_from_days(days)
	year := date.year
	return Civil(
		year: year, month: date.month, day: date.day, hour: rest / 3600,
		minute: rest % 3600 / 60, second: rest % 60, nanosecond: nanosecond,
		weekday: floor_mod(days + THURSDAY, 7),
		day_of_year: days - days_from_civil(year, 1, 1) + 1
	)
}

// The calendar fields of a local time; a date alone leaves the time at midnight.
export type LocalFields {
	year, month, day Int
	hour, minute, second, nanosecond Int = 0
}

fn local_seconds(f &LocalFields) Int {
	return (
		days_from_civil(f.year, f.month, f.day) * SECONDS_PER_DAY + f.hour * 3600
		+ f.minute * 60 + f.second
	)
}

// Whether the fields name a real date of years 1 through 9999.
fn date_valid(f &LocalFields) Bool {
	if f.year < 1 or f.year > 9999 or f.month < 1 or f.month > 12 { return false }
	return f.day >= 1 and f.day <= days_in_month(f.year, f.month)
}

// Whether the fields name a real time of day.
fn time_valid(f &LocalFields) Bool {
	if f.hour < 0 or f.hour > 23 or f.minute < 0 or f.minute > 59 { return false }
	if f.second < 0 or f.second > 59 { return false }

	return f.nanosecond >= 0 and f.nanosecond < NANOS_PER_SECOND
}

fn fields_valid(f &LocalFields) Bool {
	return date_valid(f) and time_valid(f)
}

fn append_padded(var out &BytesBuilder, number Int, width UInt) Void {
	if number < 0 {
		out.append(b'-')

		pad := if width > 1 { width - 1 } else { 0 }
		out.append_bytes((-number).to_string().pad_start(pad, "0").view_bytes())
		return
	}

	out.append_bytes(number.to_string().pad_start(width, "0").view_bytes())
}

fn parse_digits(bytes &Bytes, start, stop UInt) Int {
	v := decimal_value(bytes, start, stop - start)
	if v == null { return -1 }

	return v.to_int() or -1
}

// A fractional second read from text: its nanoseconds and where it ends.
type Fraction {
	nanos Int
	end UInt
}

// Reads the optional `.fraction` of one to nine digits at `at`.
fn parse_fraction(bytes &Bytes, at UInt) Fraction! {
	if bytes.get(at) != b'.' { return ok(Fraction(nanos: 0, end: at)) }

	fstart := at + 1
	var fend UInt = fstart
	while fend < bytes.length() and ascii_digit(bytes[fend]) {
		fend += 1
	}

	width := fend - fstart
	if width < 1 or width > 9 { return error(invalid_data()) }

	var frac = parse_digits(bytes, fstart, fend)
	for i in width..9 { frac *= 10 }
	return ok(Fraction(nanos: frac, end: fend))
}

// Reads `[+-]hh:mm` at `bytes[at..at + 6]` as seconds east of UTC, or null.
export fn parse_hhmm_offset(bytes &Bytes, at UInt) Int? {
	if bytes.length() - at != 6 or bytes.get(at + 3) != b':' { return null }

	sign := bytes.get(at)
	if sign != b'+' and sign != b'-' { return null }

	h := parse_digits(bytes, at + 1, at + 3)
	m := parse_digits(bytes, at + 4, at + 6)
	if h < 0 or h > 23 or m < 0 or m > 59 { return null }

	secs := h * 3600 + m * 60
	return if sign == b'-' { -secs } else { secs }
}

// Reads the `Z` or `+hh:mm` offset that fills `bytes[at..]`, in seconds.
fn parse_offset(bytes &Bytes, at UInt) Int! {
	if bytes.length() - at == 1 and bytes.get(at) == b'Z' { return ok(0) }

	secs := parse_hhmm_offset(bytes, at)
	if secs != null { return ok(secs) }

	return error(invalid_data())
}

// Whether the punctuation of `YYYY-MM-DDThh:mm:ss` is in place.
fn has_timestamp_shape(bytes &Bytes) Bool {
	if bytes.get(4) != b'-' or bytes.get(7) != b'-' { return false }
	if bytes.get(10) != b'T' or bytes.get(13) != b':' { return false }

	return bytes.get(16) == b':'
}

export fn time_parse_timestamp(text &String) Timestamp! {
	bytes := text.view_bytes()
	if bytes.length() < 20 or bytes.length() > 35 { return error(invalid_data()) }
	if not has_timestamp_shape(bytes) { return error(invalid_data()) }

	fraction := parse_fraction(bytes, 19)?
	offset := parse_offset(bytes, fraction.end)?
	fields := LocalFields(
		year: parse_digits(bytes, 0, 4), month: parse_digits(bytes, 5, 7),
		day: parse_digits(bytes, 8, 10), hour: parse_digits(bytes, 11, 13),
		minute: parse_digits(bytes, 14, 16), second: parse_digits(bytes, 17, 19),
		nanosecond: fraction.nanos
	)
	if not fields_valid(fields) { return error(invalid_data()) }

	unix := local_seconds(fields) - offset
	if unix < MIN_SECONDS or unix > MAX_SECONDS { return error(out_of_range()) }

	return ok(Timestamp(seconds: unix, nanos: fraction.nanos))
}

export fn normalize_timestamp(value &Timestamp) Timestamp {
	if value.nanos >= 0 and value.nanos < NANOS_PER_SECOND {
		return Timestamp(seconds: value.seconds, nanos: value.nanos)
	}

	carry := floor_div(value.nanos, NANOS_PER_SECOND)
	nanos := floor_mod(value.nanos, NANOS_PER_SECOND)
	return Timestamp(seconds: saturating_local(value.seconds, carry), nanos: nanos)
}

export fn time_timestamp_to_string(value &Timestamp) String {
	norm := normalize_timestamp(value)
	c := civil_of(norm.seconds, norm.nanos)
	var out = BytesBuilder()
	append_padded(out, c.year, 4)
	out.append(b'-')
	append_padded(out, c.month, 2)
	out.append(b'-')
	append_padded(out, c.day, 2)
	out.append(b'T')
	append_padded(out, c.hour, 2)
	out.append(b':')
	append_padded(out, c.minute, 2)
	out.append(b':')
	append_padded(out, c.second, 2)

	if norm.nanos != 0 {
		out.append(b'.')

		var frac = norm.nanos
		var width UInt = 9

		while frac % 10 == 0 {
			frac /= 10
			width -= 1
		}

		append_padded(out, frac, width)
	}

	out.append(b'Z')
	return out.build().decode_utf8() or ""
}

export fn saturating_local(seconds, offset Int) Int {
	if (
		(offset > 0 and seconds > max_int - offset)
		or (offset < 0 and seconds < min_int - offset)
	) {
		return if offset > 0 { max_int } else { min_int }
	}
	return seconds + offset
}

export fn time_timestamp_calendar(value &Timestamp, offset Int, zone String) Date {
	norm := normalize_timestamp(value)
	local := saturating_local(norm.seconds, offset)
	c := civil_of(local, norm.nanos)
	return Date(
		year: c.year, month: c.month, day: c.day, hour: c.hour, minute: c.minute,
		second: c.second, nanosecond: c.nanosecond, weekday: c.weekday,
		day_of_year: c.day_of_year, offset_seconds: offset, zone: zone
	)
}

fn starts_with_ascii(bytes &Bytes, at UInt, token &Bytes) Bool {
	end := at + token.length()
	return end <= bytes.length() and bytes.view(at, end) == token
}

fn append_offset(var out &BytesBuilder, offset_seconds Int) Void {
	out.append(if offset_seconds < 0 { b'-' } else { b'+' })

	var hours = offset_seconds / 3600
	var rem = offset_seconds % 3600

	if offset_seconds < 0 {
		hours = -hours
		rem = -rem
	}

	minutes := rem / 60
	append_padded(out, hours, 2)
	out.append(b':')
	append_padded(out, minutes, 2)
}

// The format tokens that print one calendar field, in the order of `date_token_value`.
DATE_TOKENS := ["YYYY", "MM", "DD", "HH", "mm", "ss"]

// The value of the date token `index` of `DATE_TOKENS` in `c`.
fn date_token_value(c &Civil, index UInt) Int {
	values := [c.year, c.month, c.day, c.hour, c.minute, c.second]
	return values[index]
}

// A timestamp being written by a format pattern: the output, the local calendar fields,
// the offset and the zone name.
type Rendering {
	out BytesBuilder
	c Civil
	offset Int
	zone Bytes
}

// Writes the pattern token at `p[at]` and returns how many pattern bytes it covers.
fn var Rendering.token(p &Bytes, at UInt) UInt {
	for index in 0..DATE_TOKENS.length() {
		token := DATE_TOKENS[index].view_bytes()
		if not starts_with_ascii(p, at, token) { continue }

		append_padded(
			self.out, date_token_value(self.c, index), if index == 0 { 4 } else { 2 }
		)
		return token.length()
	}

	if starts_with_ascii(p, at, "SSS".view_bytes()) {
		append_padded(self.out, self.c.nanosecond / 1000000, 3)
		return 3
	}

	if starts_with_ascii(p, at, "ZZ".view_bytes()) {
		append_offset(self.out, self.offset)
		return 2
	}

	if starts_with_ascii(p, at, "zone".view_bytes()) {
		self.out.append_bytes(self.zone)
		return 4
	}

	self.out.append(p.get(at))
	return 1
}

export fn time_timestamp_format(
	value &Timestamp, pattern &String, offset Int, zone &String
) String {
	norm := normalize_timestamp(value)
	var run = Rendering(
		out: BytesBuilder(),
		c: civil_of(saturating_local(norm.seconds, offset), norm.nanos), offset: offset,
		zone: zone.view_bytes().clone()
	)
	p := pattern.view_bytes()
	var at UInt = 0
	while at < p.length() { at += run.token(p, at) }
	return run.out.build().decode_utf8() or ""
}

export fn time_local_from_calendar(fields &LocalFields) Int! {
	if not fields_valid(fields) { return error(out_of_range()) }
	return ok(local_seconds(fields))
}

export fn time_from_local(local, nanosecond, offset Int) Timestamp! {
	if (
		(offset < 0 and local > max_int + offset)
		or (offset > 0 and local < min_int + offset)
	) {
		return error(out_of_range())
	}

	unix_seconds := local - offset
	if unix_seconds < MIN_SECONDS or unix_seconds > MAX_SECONDS {
		return error(out_of_range())
	}

	return ok(Timestamp(seconds: unix_seconds, nanos: nanosecond))
}

// ---- timezone database & host zone ----

fn be_u32(tz &Bytes, at UInt) UInt {
	return tz.uint32_be(at).get_or(0).to_uint64()
}

export fn time_zone_data(name &String) Bytes {
	tz := msrt_tzdata_bytes()
	total := tz.length()
	if total < 12 { return Bytes([]) }

	wanted := name.view_bytes()
	version_end := 8 + be_u32(tz, 4)
	if version_end + 4 > total { return Bytes([]) }

	var at = version_end + 4

	for _entry in 0..be_u32(tz, version_end) {
		if at + 1 > total { return Bytes([]) }

		length := tz.get(at).to_uint64()
		data_at := at + 1 + length
		if data_at + 8 > total { return Bytes([]) }

		if length == wanted.length() and starts_with_ascii(tz, at + 1, wanted) {
			off := be_u32(tz, data_at)
			len := be_u32(tz, data_at + 4)
			if off + len > total { return Bytes([]) }

			return tz.view(off, off + len).clone()
		}

		at = data_at + 8
	}

	return Bytes([])
}

fn after_zoneinfo(data &Bytes, start UInt) UInt? {
	marker := "zoneinfo/".view_bytes()
	hit := data.view(start, data.length()).last_index_of(marker)
	if hit != null { return start + hit + marker.length() }

	return null
}

fn prefixed_zone(prefix &String, bytes &Bytes, start UInt) String {
	if bytes.length() - start > ZONE_NAME_MAX { return "" }

	name := bytes.view(start, bytes.length()).decode_utf8()
	if name != null { return prefix + name }

	return ""
}

// The zone named by the `TZ` setting `tz`.
fn zone_from_env(tz &Bytes) String {
	var start UInt = 0
	if not tz.is_empty() and tz.get(0) == b':' { start = 1 }
	if tz.length() - start > ZONE_NAME_MAX { return "" }

	cut := after_zoneinfo(tz, start) or start
	if cut == tz.length() { return "tz:UTC" }

	return prefixed_zone("tz:", tz, cut)
}

// The zone named by the Windows zone setting `wzone`.
fn zone_from_windows(wzone &String) String {
	wbytes := wzone.view_bytes()
	if wbytes.length() > ZONE_NAME_MAX or not is_valid(wbytes) { return "" }

	return "windows:" + wzone
}

export fn time_system_zone() String {
	tz := sys_env_tz()
	if tz != null { return zone_from_env(tz) }

	wzone := sys_windows_zone()
	if not wzone.is_empty() { return zone_from_windows(wzone) }

	link := sys_localtime_link()
	if link == null { return "" }

	after := after_zoneinfo(link, 0)
	if after == null { return "" }

	return prefixed_zone("link:", link, after)
}

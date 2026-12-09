// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	CInt, CSize, ConstPtr, Ptr, bytes_ptr, pointer_to from "@std/c.ms",
	panic from "@std/core.ms",
	is_valid from "@std/data/utf8.ms",
	wrapping_subtract from "@std/math/bits.ms",
	max_int, min_int from "@std/math/math.ms",
	Date, Instant, Timestamp from "@std/time.ms",

	msrt_bytes_from_ptr from "@std/internal/c_bytes.ms",
	to_csize from "@std/internal/c_int.ms",
	invalid_data, out_of_range from "@std/internal/errors.ms",
	sys_env_tz,
	sys_localtime_file,
	sys_localtime_link,
	sys_wall_clock_now,
	sys_windows_zone from "@std/internal/time_sys.ms",
)

extern fn memcpy(dst Ptr[Void], src ConstPtr[Void], n CSize) Ptr[Void]?

extern fn memcmp(a, b ConstPtr[Void], n CSize) CInt

extern fn msrt_start_nanos() Int

extern fn ms_sys_monotonic_ns() Int

extern fn ms_tzdata_at(off CSize) ConstPtr[UInt8]

extern fn ms_tzdata_len() CSize

MIN_SECONDS := -62135596800
MAX_SECONDS := 253402300799
SECONDS_PER_DAY := 86400
NANOS_PER_SECOND := 1000000000
DAYS_PER_ERA := 146097
DAYS_FROM_YEAR_0000_TO_1970 := 719468
THURSDAY := 4
MONOTONIC_DOMAIN := 1
ZONE_NAME_MAX UInt := 4096

fn overflow_fault(op_name, left_label, right_label String, left, right Int) Void {
	scale := right_label == "factor" or right_label == "divisor"
	unit := if scale { "" } else { " (nanoseconds)" }
	panic(
		f"{op_name}: overflow; found {left_label} (nanoseconds) {left} and {right_label}{unit} {right}; result nanoseconds must be between {min_int} and {max_int}"
	)
}

fn range_fault(operation String, value Int) Void {
	panic(
		f"{operation}: value (nanoseconds) must be between -9223372036854775807 and {max_int}, found {value}"
	)
}

fn checked_add(op_name, left_label, right_label String, left, right Int) Int {
	if (
		(right > 0 and left > max_int - right) or (right < 0 and left < min_int - right)
	) {
		overflow_fault(op_name, left_label, right_label, left, right)
		return 0
	}

	return left + right
}

fn checked_subtract(op_name, left_label, right_label String, left, right Int) Int {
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

export fn time_duration_to_microseconds(value Int) Int {
	return value / 1000
}

export fn time_duration_to_milliseconds(value Int) Int {
	return value / 1000000
}

export fn time_duration_to_seconds(value Int) Float {
	return value.to_float() / 1e9
}

export fn time_duration_to_minutes(value Int) Float {
	return value.to_float() / 6e10
}

export fn time_duration_to_hours(value Int) Float {
	return value.to_float() / 3.6e12
}

fn check_same_clock(a, b Instant) Void {
	if a.domain != b.domain {
		panic("instants belong to different clock domains")
	}
}

export fn time_instant_shift(value Instant, duration Int) Instant {
	tick := checked_add("Instant.shift", "value", "duration", value.tick, duration)
	return Instant(domain: value.domain, tick: tick)
}

export fn time_instant_difference(left, other Instant) Int {
	check_same_clock(left, other)
	return checked_subtract(
		"Instant.difference", "value", "other", left.tick, other.tick
	)
}

export fn time_instant_compare(left, other Instant) Int {
	check_same_clock(left, other)
	if left.tick > other.tick { return 1 }
	if left.tick < other.tick { return -1 }

	return 0
}

export fn time_clock_now() Instant {
	return Instant(
		domain: MONOTONIC_DOMAIN,
		tick: wrapping_subtract(ms_sys_monotonic_ns(), msrt_start_nanos())
	)
}

export fn time_wall_clock_now() Timestamp {
	return sys_wall_clock_now()
}

// ---- civil calendar math (Howard Hinnant) ----

export fn floor_div(a, b Int) Int {
	q := a / b
	if a % b != 0 and (a < 0) != (b < 0) { return q - 1 }

	return q
}

export fn floor_mod(a, b Int) Int {
	return a - floor_div(a, b) * b
}

export fn is_leap(year Int) Bool {
	return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)
}

fn days_in_month(year, month Int) Int {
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

fn civil_of(local_seconds, nanosecond Int) Civil {
	days := floor_div(local_seconds, SECONDS_PER_DAY)
	rest := floor_mod(local_seconds, SECONDS_PER_DAY)
	z := days + DAYS_FROM_YEAR_0000_TO_1970
	era := floor_div(z, DAYS_PER_ERA)
	doe := z - era * DAYS_PER_ERA
	yoe := (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365
	doy := doe - (365 * yoe + yoe / 4 - yoe / 100)
	mp := (5 * doy + 2) / 153
	month := if mp < 10 { mp + 3 } else { mp - 9 }
	year := yoe + era * 400 + (if month <= 2 { 1 } else { 0 })
	day := doy - (153 * mp + 2) / 5 + 1
	return Civil(
		year: year, month: month, day: day, hour: rest / 3600, minute: rest % 3600 / 60,
		second: rest % 60, nanosecond: nanosecond,
		weekday: floor_mod(days + THURSDAY, 7),
		day_of_year: days - days_from_civil(year, 1, 1) + 1
	)
}

// The calendar fields of a local time.
export type LocalFields {
	year, month, day, hour, minute, second, nanosecond Int
}

fn local_seconds(f LocalFields) Int {
	return (
		days_from_civil(f.year, f.month, f.day) * SECONDS_PER_DAY + f.hour * 3600
		+ f.minute * 60 + f.second
	)
}

// Whether the fields name a real date of years 1 through 9999.
fn date_valid(f LocalFields) Bool {
	if f.year < 1 or f.year > 9999 or f.month < 1 or f.month > 12 { return false }
	return f.day >= 1 and f.day <= days_in_month(f.year, f.month)
}

// Whether the fields name a real time of day.
fn time_valid(f LocalFields) Bool {
	if f.hour < 0 or f.hour > 23 or f.minute < 0 or f.minute > 59 { return false }
	if f.second < 0 or f.second > 59 { return false }

	return f.nanosecond >= 0 and f.nanosecond < NANOS_PER_SECOND
}

fn fields_valid(f LocalFields) Bool {
	return date_valid(f) and time_valid(f)
}

fn append_padded(var out BytesBuilder, number Int, width UInt) Void {
	var rev List[UInt8] = []
	var n = number
	if n == 0 { rev.append(48) }

	// The remainder of a negative number is negative, so take its magnitude.
	while n != 0 {
		d := n % 10
		rev.append((48 + (if d < 0 { -d } else { d })).to_uint8() or 0)
		n /= 10
	}

	count := rev.length()
	sign UInt := if number < 0 { 1 } else { 0 }
	if number < 0 { out.append(45) }

	padding := if width > count + sign { width - count - sign } else { 0 }
	for _pad in 0..padding { out.append(48) }

	var k = count

	while k > 0 {
		k -= 1
		out.append(rev[k])
	}
}

fn append_padded_digits_list(number Int, width UInt) List[UInt8] {
	var b = BytesBuilder()
	append_padded(b, number, width)
	return b.build().values()
}

fn parse_digits(bytes Bytes, start, stop UInt) Int {
	var result = 0
	var i UInt = start

	while i < stop {
		ch := bytes.get(i).to_int()
		if ch < 48 or ch > 57 { return -1 }

		result = result * 10 + (ch - 48)
		i += 1
	}

	return result
}

// A fractional second read from text: its nanoseconds and where it ends.
type Fraction {
	nanos Int
	end UInt
}

// Reads the optional `.fraction` of one to nine digits at `at`.
fn parse_fraction(bytes Bytes, at UInt) Fraction! {
	if bytes.get(at).to_int() != 46 { return ok(Fraction(nanos: 0, end: at)) }

	fstart := at + 1
	var fend UInt = fstart
	while fend < bytes.length() and is_digit_byte(bytes.get(fend).to_int()) {
		fend += 1
	}

	width := fend - fstart
	if width < 1 or width > 9 { return error(invalid_data()) }

	var frac = parse_digits(bytes, fstart, fend)
	for i in width..9 { frac *= 10 }
	return ok(Fraction(nanos: frac, end: fend))
}

fn is_digit_byte(b Int) Bool {
	return b >= 48 and b <= 57
}

// Reads the `Z` or `+hh:mm` offset that fills `bytes[at..]`, in seconds.
fn parse_offset(bytes Bytes, at UInt) Int! {
	rem := bytes.length() - at
	if rem == 1 and bytes.get(at).to_int() == 90 { return ok(0) }
	if rem != 6 or bytes.get(at + 3).to_int() != 58 { return error(invalid_data()) }

	sign_b := bytes.get(at).to_int()
	if sign_b != 43 and sign_b != 45 { return error(invalid_data()) }

	return parse_clock_offset(bytes, at, sign_b == 45)
}

// Reads the `hh:mm` of an offset at `bytes[at + 1..at + 6]`, in seconds.
fn parse_clock_offset(bytes Bytes, at UInt, negative Bool) Int! {
	off_h := parse_digits(bytes, at + 1, at + 3)
	off_m := parse_digits(bytes, at + 4, at + 6)
	if off_h < 0 or off_h > 23 or off_m < 0 or off_m > 59 {
		return error(invalid_data())
	}

	secs := off_h * 3600 + off_m * 60
	return ok(if negative { -secs } else { secs })
}

// Whether the punctuation of `YYYY-MM-DDThh:mm:ss` is in place.
fn has_timestamp_shape(bytes Bytes) Bool {
	if bytes.get(4).to_int() != 45 or bytes.get(7).to_int() != 45 { return false }
	if bytes.get(10).to_int() != 84 or bytes.get(13).to_int() != 58 { return false }

	return bytes.get(16).to_int() == 58
}

export fn time_parse_timestamp(text String) Timestamp! {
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

export fn time_timestamp_to_string(value Timestamp) String {
	c := civil_of(value.seconds, value.nanos)
	var out = BytesBuilder()
	append_padded(out, c.year, 4)
	out.append(45)
	append_padded(out, c.month, 2)
	out.append(45)
	append_padded(out, c.day, 2)
	out.append(84)
	append_padded(out, c.hour, 2)
	out.append(58)
	append_padded(out, c.minute, 2)
	out.append(58)
	append_padded(out, c.second, 2)

	if value.nanos != 0 {
		out.append(46)

		frac := append_padded_digits_list(value.nanos, 9)
		var end = frac.length()
		while end > 0 and frac[end - 1].to_int() == 48 {
			end -= 1
		}
		for i in 0..end {
			out.append(frac[i])
		}
	}

	out.append(90)
	return out.build().decode_utf8() or ""
}

fn saturating_local(seconds, offset Int) Int {
	if (
		(offset > 0 and seconds > max_int - offset)
		or (offset < 0 and seconds < min_int - offset)
	) {
		return if offset > 0 { max_int } else { min_int }
	}
	return seconds + offset
}

export fn time_timestamp_calendar(value Timestamp, offset Int, zone String) Date {
	local := saturating_local(value.seconds, offset)
	c := civil_of(local, value.nanos)
	return Date(
		year: c.year, month: c.month, day: c.day, hour: c.hour, minute: c.minute,
		second: c.second, nanosecond: c.nanosecond, weekday: c.weekday,
		day_of_year: c.day_of_year, offset_seconds: offset, zone: zone.clone()
	)
}

fn starts_with_ascii(bytes Bytes, at UInt, token Bytes) Bool {
	tlen := token.length()
	if bytes.length() - at < tlen { return false }

	for i in 0..tlen {
		if bytes.get(at + i) != token.get(i) { return false }
	}
	return true
}

fn append_offset(var out BytesBuilder, offset_seconds Int) Void {
	out.append(if offset_seconds < 0 { 45 } else { 43 })

	var hours = offset_seconds / 3600
	var rem = offset_seconds % 3600

	if offset_seconds < 0 {
		hours = -hours
		rem = -rem
	}

	minutes := rem / 60
	append_padded(out, hours, 2)
	out.append(58)
	append_padded(out, minutes, 2)
}

// The format tokens that print one calendar field, in the order of `date_token_value`.
DATE_TOKENS := ["YYYY", "MM", "DD", "HH", "mm", "ss"]

// The value of the date token `index` of `DATE_TOKENS` in `c`.
fn date_token_value(c Civil, index UInt) Int {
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
fn var Rendering.token(p Bytes, at UInt) UInt {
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
	value Timestamp, pattern String, offset Int, zone String
) String {
	var run = Rendering(
		out: BytesBuilder(),
		c: civil_of(saturating_local(value.seconds, offset), value.nanos),
		offset: offset, zone: zone.view_bytes().clone()
	)
	p := pattern.view_bytes()
	var at UInt = 0
	while at < p.length() { at += run.token(p, at) }
	return run.out.build().decode_utf8() or ""
}

export fn time_local_from_calendar(fields LocalFields) Int! {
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

extern type Be32 {
	b0, b1, b2, b3 UInt8
}

fn be_u32(at UInt) UInt {
	var w = Be32(b0: 0, b1: 0, b2: 0, b3: 0)
	void memcpy(pointer_to(w), ms_tzdata_at(to_csize(at)), 4)
	return (
		w.b0.to_uint64() * 16777216 + w.b1.to_uint64() * 65536 + w.b2.to_uint64() * 256
		+ w.b3.to_uint64()
	)
}

fn read_u8(at UInt) UInt {
	var b UInt8 = 0
	void memcpy(pointer_to(b), ms_tzdata_at(to_csize(at)), 1)
	return b.to_uint64()
}

// The zone data whose offset and length are stored at `data_at`, or nothing when they
// reach past the `total` bytes of the database.
fn zone_payload(data_at, total UInt) Bytes {
	off := be_u32(data_at)
	len := be_u32(data_at + 4)
	if off + len > total { return Bytes([]) }

	return msrt_bytes_from_ptr(ms_tzdata_at(to_csize(off)), len)
}

// Whether the zone entry at `at` of the embedded database is named `wanted`.
fn zone_entry_named(at, length UInt, wanted Bytes) Bool {
	if length != wanted.length() { return false }
	if length == 0 { return true }

	return (
		memcmp(
			ms_tzdata_at(to_csize(at + 1)), bytes_ptr(wanted), to_csize(length)
		) == 0
	)
}

export fn time_zone_data(name String) Bytes {
	total := ms_tzdata_len()
	if total < 12 { return Bytes([]) }

	wanted := name.view_bytes()
	version_end := 8 + be_u32(4)
	if version_end + 4 > total { return Bytes([]) }

	var at = version_end + 4

	for _entry in 0..be_u32(version_end) {
		if at + 1 > total { return Bytes([]) }

		length := read_u8(at)
		data_at := at + 1 + length
		if data_at + 8 > total { return Bytes([]) }
		if zone_entry_named(at, length, wanted) {
			return zone_payload(data_at, total)
		}

		at = data_at + 8
	}

	return Bytes([])
}

fn after_zoneinfo(data Bytes, start UInt) UInt? {
	marker := "zoneinfo/".view_bytes()
	mlen := marker.length()
	n := data.length()
	if n - start < mlen { return null }

	var found UInt? = null
	var i = start

	while i <= n - mlen {
		if starts_with_ascii(data, i, marker) {
			found = i + mlen
		}
		i += 1
	}

	return found
}

fn finish_prefixed_zone(prefix String, bytes Bytes) String {
	if not is_valid(bytes) { return "" }

	name := bytes.decode_utf8()
	if name == null { return "" }

	return prefix + name
}

fn prefixed_zone(prefix String, bytes Bytes, start UInt) String {
	len := bytes.length() - start
	if len > ZONE_NAME_MAX { return "" }
	if start == 0 { return finish_prefixed_zone(prefix, bytes) }
	if sliced := bytes.slice(start, bytes.length()) {
		return finish_prefixed_zone(prefix, sliced)
	}

	return ""
}

// The zone named by the `TZ` setting `tz`.
fn zone_from_env(tz Bytes) String {
	var start UInt = 0
	if not tz.is_empty() and tz.get(0).to_int() == 58 { start = 1 }
	if tz.length() - start > ZONE_NAME_MAX { return "" }

	cut := after_zoneinfo(tz, start) or start
	if cut == tz.length() { return "tz:UTC" }

	return prefixed_zone("tz:", tz, cut)
}

// The zone named by the Windows zone setting `wzone`.
fn zone_from_windows(wzone String) String {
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

export fn time_system_zone_file() Bytes! {
	return ok(sys_localtime_file())
}

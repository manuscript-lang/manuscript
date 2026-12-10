import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	invalid_input from "@std/internal/runtime/errors.ms",
)

MAX_BRACE_RESULTS UInt := 1025
MAX_BRACE_RANGE := 1024
export MAX_NESTING := 64
RANGE_LIMIT := 100000
// A position that is absent.
NO_POS UInt := 18446744073709551615

export fn slice_bytes(data &Bytes, start, end UInt) Bytes {
	clamped := if end < data.length() { end } else { data.length() }
	if start >= clamped { return Bytes([]) }

	return data.view(start, clamped).clone()
}

export fn has_nul_byte(data &Bytes) Bool {
	return data.index_of_byte(0, 0) != null
}

export fn slash_bytes(text &String, windows Bool) Bytes {
	raw := text.view_bytes()
	if not windows { return raw.clone() }

	len := raw.length()
	var found_backslash = false
	var i UInt = 0

	while i < len {
		if raw[i] == 92 {
			found_backslash = true
			break
		}

		i += 1
	}

	if not found_backslash { return raw.clone() }

	var out = BytesBuilder()
	out.reserve(len)
	i = 0

	while i < len {
		b := raw[i]

		if b == 92 {
			out.append(47)
		} else {
			out.append(b)
		}

		i += 1
	}

	return out.build()
}

// ---- Brace expansion ----

type BraceScan {
	escaped, in_class Bool = false
}

fn var BraceScan.step(byte UInt8) Bool {
	if self.escaped {
		self.escaped = false
		return false
	}

	if byte == 92 {
		self.escaped = true
		return false
	}

	if self.in_class {
		if byte == 93 { self.in_class = false }
		return false
	}

	if byte == 91 {
		self.in_class = true
		return false
	}

	return true
}

fn find_open_brace(pattern &Bytes, from UInt) UInt {
	var scan = BraceScan()

	for i in from..pattern.length() {
		b := pattern[i]
		if scan.step(b) and b == 123 { return i }
	}

	return NO_POS
}

fn find_close_brace(pattern &Bytes, open UInt) UInt? {
	var depth = 1
	var scan = BraceScan()

	for i in (open + 1)..pattern.length() {
		b := pattern[i]
		if not scan.step(b) { continue }

		if b == 123 {
			depth += 1
		} else if b == 125 {
			depth -= 1
			if depth == 0 { return i }
		}
	}

	return null
}

fn split_brace_parts(inside &Bytes) List[Bytes] {
	var parts = List[Bytes]()
	var scan = BraceScan()
	var nested = 0
	var start UInt = 0
	len := inside.length()

	for i in 0..len {
		b := inside[i]
		if not scan.step(b) { continue }

		if b == 123 {
			nested += 1
		} else if b == 125 {
			nested -= 1
		} else if b == 44 and nested == 0 {
			parts.append(slice_bytes(inside, start, i))
			start = i + 1
		}
	}

	parts.append(slice_bytes(inside, start, len))
	return parts
}

fn contains_dots(inside &Bytes) Bool {
	len := inside.length()
	if len < 2 { return false }

	for i in 0..(len - 1) {
		if inside[i] == 46 and inside[i + 1] == 46 { return true }
	}
	return false
}

fn split_dots(inside &Bytes) List[Bytes] {
	var fields = List[Bytes]()
	var start UInt = 0
	var i UInt = 0
	len := inside.length()

	while i <= len {
		at_dots := i + 1 < len and inside[i] == 46 and inside[i + 1] == 46

		if i != len and not at_dots {
			i += 1
			continue
		}

		fields.append(slice_bytes(inside, start, i))
		start = i + 2
		i += 2
	}

	return fields
}

type ParsedInt64 {
	negative Bool
	magnitude UInt64
}

fn parse_magnitude(text &Bytes, from UInt, max_mag UInt64) UInt64? {
	var magnitude UInt64 = 0
	i64_max UInt64 := 9223372036854775807
	u64_max := i64_max * 2 + 1

	for i in from..text.length() {
		b := text[i]
		if b < 48 or b > 57 { return null }

		digit UInt64 := (b - 48).to_int().to_uint64() or 0
		if magnitude > (u64_max - digit) / 10 { return null }

		magnitude = magnitude * 10 + digit
	}

	if magnitude > max_mag { return null }

	return magnitude
}

fn parse_uint64_int(text &Bytes) ParsedInt64? {
	len := text.length()
	if len == 0 { return null }

	negative := text[0] == 45
	signed := negative or text[0] == 43
	from UInt := if signed { 1 } else { 0 }
	if from == len { return null }

	i64_max UInt64 := 9223372036854775807
	max_mag := if negative { i64_max + 1 } else { i64_max }
	magnitude := parse_magnitude(text, from, max_mag)
	if magnitude == null { return null }

	return ParsedInt64(negative: negative, magnitude: magnitude)
}

fn parse_bounded_int(text &Bytes) Int? {
	parsed := parse_uint64_int(text)
	if parsed == null { return null }
	if parsed.magnitude > 9223372036854775807 { return null }

	mag := parsed.magnitude.to_int() or 0
	return if parsed.negative { -mag } else { mag }
}

fn is_ascii_alpha(b UInt8) Bool {
	return (b >= 65 and b <= 90) or (b >= 97 and b <= 122)
}

type RangeSpec {
	low, high Int
	step UInt64
	alphabetic Bool
	width UInt
}

fn pad_width(endpoint &Bytes, current UInt) UInt {
	len := endpoint.length()
	skip UInt := if len != 0 and endpoint[0] == 45 { 1 } else { 0 }
	tail := len - skip
	if tail > 1 and endpoint[skip] == 48 and tail > current { return tail }

	return current
}

type RangeEnds {
	low, high Int
	alphabetic Bool
}

fn range_step(fields &List[Bytes]) UInt64? {
	if fields.length() != 3 { return 1 }

	parsed := parse_uint64_int(fields[2])
	if parsed == null or parsed.magnitude == 0 { return null }

	return parsed.magnitude
}

fn range_ends(first, second &Bytes) RangeEnds? {
	first_int := parse_bounded_int(first)
	second_int := parse_bounded_int(second)
	if first_int != null and second_int != null {
		return RangeEnds(low: first_int, high: second_int, alphabetic: false)
	}
	if first.length() != 1 or second.length() != 1 { return null }
	if not is_ascii_alpha(first[0]) or not is_ascii_alpha(second[0]) { return null }

	return RangeEnds(low: first[0].to_int(), high: second[0].to_int(), alphabetic: true)
}

fn in_range_limit(n Int) Bool {
	return n >= (-RANGE_LIMIT) and n <= RANGE_LIMIT
}

fn parse_range(fields &List[Bytes]) RangeSpec? {
	step := range_step(fields)
	if step == null { return null }

	ends := range_ends(fields[0], fields[1])
	if ends == null { return null }
	if not in_range_limit(ends.low) or not in_range_limit(ends.high) { return null }

	low := ends.low
	high := ends.high
	diff := if low > high { low - high } else { high - low }
	span UInt64 := diff.to_uint64() or 0
	if span / step > (MAX_BRACE_RANGE.to_uint64() or 0) { return null }

	var width UInt = 0
	width = pad_width(fields[0], width)
	width = pad_width(fields[1], width)
	return RangeSpec(
		low: low, high: high, step: step, alphabetic: ends.alphabetic, width: width
	)
}

fn format_range_element(spec &RangeSpec, n Int) Bytes {
	if spec.alphabetic { return Bytes([n.to_uint8() or 0]) }

	var digits = List[UInt8]()
	var mag = if n < 0 { -n } else { n }

	while true {
		digits.append((48 + (mag % 10)).to_uint8() or 48)
		mag /= 10
		if mag == 0 { break }
	}

	var out = BytesBuilder()
	if n < 0 { out.append(45) }
	for _pad in digits.length()..spec.width {
		out.append(48)
	}

	var idx UInt = digits.length()

	while idx > 0 {
		idx -= 1
		out.append(digits[idx])
	}

	return out.build()
}

fn concat3(prefix, middle, suffix &Bytes) Bytes {
	var out = BytesBuilder()
	out.reserve(prefix.length() + middle.length() + suffix.length())
	out.append_bytes(prefix)
	out.append_bytes(middle)
	out.append_bytes(suffix)
	return out.build()
}

fn expand_alternative(
	prefix, middle, suffix &Bytes, depth Int, var out &List[Bytes]
) Void! {
	whole := concat3(prefix, middle, suffix)
	expanded := expand_braces(whole, depth + 1)?
	if out.length() + expanded.length() > MAX_BRACE_RESULTS {
		return error(invalid_input())
	}

	out.extend(expanded)
}

fn next_range_value(spec &RangeSpec, n Int) Int? {
	direction := if spec.low > spec.high { -1 } else { 1 }
	remaining := if direction > 0 { spec.high - n } else { n - spec.high }
	rem_u64 UInt64 := remaining.to_uint64() or 0
	if rem_u64 < spec.step { return null }

	step_i := spec.step.to_int() or 0
	return n + direction * step_i
}

fn expand_range(pattern &Bytes, open, close UInt, depth Int) List[Bytes]! {
	inside := slice_bytes(pattern, open + 1, close)
	fields := split_dots(inside)
	if fields.length() < 2 or fields.length() > 3 { return error(invalid_input()) }

	spec := parse_range(fields)
	if spec == null { return error(invalid_input()) }

	prefix := slice_bytes(pattern, 0, open)
	suffix := slice_bytes(pattern, close + 1, pattern.length())
	var n = spec.low
	var out = List[Bytes]()

	while true {
		elem := format_range_element(spec, n)
		expand_alternative(prefix, elem, suffix, depth, out)?

		following := next_range_value(spec, n)
		if following == null { return ok(out) }

		n = following
	}
}

fn expand_parts(
	pattern &Bytes, open, close UInt, depth Int, parts &List[Bytes]
) List[Bytes]! {
	prefix := slice_bytes(pattern, 0, open)
	suffix := slice_bytes(pattern, close + 1, pattern.length())
	var out = List[Bytes]()
	for part in parts {
		expand_alternative(prefix, part, suffix, depth, out)?
	}
	return ok(out)
}

export fn expand_braces(pattern &Bytes, depth Int) List[Bytes]! {
	if depth > MAX_NESTING { return error(invalid_input()) }

	var from UInt = 0

	while true {
		open := find_open_brace(pattern, from)
		if open == NO_POS { return ok([pattern.clone()]) }

		close := find_close_brace(pattern, open)
		if close == null { return error(invalid_input()) }

		inside := slice_bytes(pattern, open + 1, close)
		parts := split_brace_parts(inside)
		if parts.length() > 1 {
			return expand_parts(pattern, open, close, depth, parts)
		}
		if contains_dots(inside) { return expand_range(pattern, open, close, depth) }

		from = close + 1
	}
}

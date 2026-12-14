import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	invalid_input from "@std/internal/runtime/errors.ms",
	ascii_letter from "@std/internal/text/ascii.ms",
)

MAX_BRACE_RESULTS UInt := 1025
MAX_BRACE_RANGE := 1024
export MAX_NESTING := 64
RANGE_LIMIT := 100000

export fn slice_bytes(data &Bytes, start, end UInt) Bytes {
	clamped := end.min(data.length())
	if start >= clamped { return Bytes([]) }

	return data.view(start, clamped).clone()
}

export fn slash_bytes(text &String, windows Bool) Bytes {
	if not windows { return text.view_bytes().clone() }
	return text.replace("\\", "/").view_bytes().clone()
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

	if byte == b'\\' {
		self.escaped = true
		return false
	}

	if self.in_class {
		if byte == b']' { self.in_class = false }
		return false
	}

	if byte == b'[' {
		self.in_class = true
		return false
	}

	return true
}

fn find_open_brace(pattern &Bytes, from UInt) UInt? {
	var scan = BraceScan()

	for i in from..pattern.length() {
		b := pattern[i]
		if scan.step(b) and b == b'{' { return i }
	}

	return null
}

fn find_close_brace(pattern &Bytes, open UInt) UInt? {
	var depth = 1
	var scan = BraceScan()

	for i in (open + 1)..pattern.length() {
		b := pattern[i]
		if not scan.step(b) { continue }

		if b == b'{' {
			depth += 1
		} else if b == b'}' {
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

		if b == b'{' {
			nested += 1
		} else if b == b'}' {
			nested -= 1
		} else if b == b',' and nested == 0 {
			parts.append(slice_bytes(inside, start, i))
			start = i + 1
		}
	}

	parts.append(slice_bytes(inside, start, len))
	return parts
}

fn split_dots(inside &Bytes) List[Bytes] {
	var fields = List[Bytes]()
	var start UInt = 0
	dots := "..".view_bytes()

	while true {
		at := inside.view(start, inside.length()).index_of(dots)

		if at == null {
			fields.append(slice_bytes(inside, start, inside.length()))
			return fields
		}

		fields.append(slice_bytes(inside, start, start + at))
		start += at + 2
	}
}

fn parse_bounded_int(text &Bytes) Int? {
	s := text.decode_utf8()
	if s == null { return null }

	n := s.parse_int()
	if n == null or n == -9223372036854775807 - 1 { return null }

	return n
}

type RangeSpec {
	low, high Int
	step UInt64
	alphabetic Bool
	width UInt
}

fn pad_width(endpoint &Bytes, current UInt) UInt {
	len := endpoint.length()
	skip UInt := if len != 0 and endpoint[0] == b'-' { 1 } else { 0 }
	tail := len - skip
	if tail > 1 and endpoint[skip] == b'0' and tail > current { return tail }

	return current
}

type RangeEnds {
	low, high Int
	alphabetic Bool
}

fn range_step(fields &List[Bytes]) UInt64? {
	if fields.length() != 3 { return 1 }

	s := fields[2].decode_utf8()
	if s == null { return null }

	n := s.parse_int()
	if n == null or n == 0 { return null }
	if n == -9223372036854775807 - 1 { return 9223372036854775808 }

	return (if n < 0 { -n } else { n }).to_uint64() or 0
}

fn range_ends(first, second &Bytes) RangeEnds? {
	first_int := parse_bounded_int(first)
	second_int := parse_bounded_int(second)
	if first_int != null and second_int != null {
		return RangeEnds(low: first_int, high: second_int, alphabetic: false)
	}
	if first.length() != 1 or second.length() != 1 { return null }
	if not ascii_letter(first[0].to_int()) or not ascii_letter(second[0].to_int()) {
		return null
	}

	return RangeEnds(low: first[0].to_int(), high: second[0].to_int(), alphabetic: true)
}

fn in_range_limit(n Int) Bool {
	return n >= -RANGE_LIMIT and n <= RANGE_LIMIT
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
	if (diff.to_uint64() or 0) / step > (MAX_BRACE_RANGE.to_uint64() or 0) {
		return null
	}

	width := pad_width(fields[1], pad_width(fields[0], 0))
	return RangeSpec(
		low: low, high: high, step: step, alphabetic: ends.alphabetic, width: width
	)
}

fn format_range_element(spec &RangeSpec, n Int) Bytes {
	if spec.alphabetic { return Bytes([n.to_uint8_wrapping()]) }

	neg := n < 0
	digits := (if neg { -n } else { n }).to_string()
	var out = if neg { "-" } else { "" }
	if digits.length() < spec.width {
		out += "0".repeat(spec.width - digits.length())
	}
	return (out + digits).view_bytes().clone()
}

fn expand_alternative(
	prefix, middle, suffix &Bytes, depth Int, var out &List[Bytes]
) Void! {
	var whole = BytesBuilder()
	whole.reserve(prefix.length() + middle.length() + suffix.length())
	whole.append_bytes(prefix)
	whole.append_bytes(middle)
	whole.append_bytes(suffix)

	expanded := expand_braces(whole.build(), depth + 1)?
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
		if open == null { return ok([pattern.clone()]) }

		close := find_close_brace(pattern, open)
		if close == null { return error(invalid_input()) }

		inside := slice_bytes(pattern, open + 1, close)
		parts := split_brace_parts(inside)
		if parts.length() > 1 {
			return expand_parts(pattern, open, close, depth, parts)
		}
		if inside.contains("..".view_bytes()) {
			return expand_range(pattern, open, close, depth)
		}

		from = close + 1
	}
}

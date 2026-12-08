import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	msrt_bits_bit_and,
	msrt_bits_bit_or,
	msrt_bits_bit_xor,
	msrt_bits_shift_left,
	msrt_bits_shift_right_unsigned,
	msrt_bits_trailing_zeros from "@std/internal/math.ms",
)

MAX_PATTERN_BYTES := 4096
MAX_BRACE_RESULTS := 1025
MAX_BRACE_RANGE := 1024
MAX_NESTING := 64
RANGE_LIMIT := 100000

fn invalid_glob() Error {
	return Error("invalid input", kind: "EINVAL")
}

fn slice_bytes(data Bytes, start, end Int) Bytes {
	clamped := if end < data.length() { end } else { data.length() }
	if start < 0 or start >= clamped { return Bytes([]) }

	return data.view(start, clamped).clone()
}

fn has_nul_byte(data Bytes) Bool {
	return data.index_of_byte(0, 0) != null
}

fn slash_bytes(text String, windows Bool) Bytes {
	raw := text.view_bytes()
	if not windows { return raw.clone() }

	len := raw.length()
	var found_backslash = false
	var i = 0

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

fn find_open_brace(pattern Bytes, from Int) Int {
	var scan = BraceScan()

	for i in from..pattern.length() {
		b := pattern[i]
		if scan.step(b) and b == 123 { return i }
	}

	return -1
}

fn find_close_brace(pattern Bytes, open Int) Int? {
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

fn split_brace_parts(inside Bytes) List[Bytes] {
	var parts = List[Bytes]()
	var scan = BraceScan()
	var nested = 0
	var start = 0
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

fn contains_dots(inside Bytes) Bool {
	len := inside.length()
	if len < 2 { return false }

	for i in 0..(len - 1) {
		if inside[i] == 46 and inside[i + 1] == 46 { return true }
	}
	return false
}

fn split_dots(inside Bytes) List[Bytes] {
	var fields = List[Bytes]()
	var start = 0
	var i = 0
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

fn parse_uint64_int(text Bytes) ParsedInt64? {
	len := text.length()
	if len == 0 { return null }

	var i = 0
	var negative = false

	if text[0] == 43 or text[0] == 45 {
		negative = text[0] == 45
		i = 1
	}

	if i == len { return null }

	var magnitude UInt64 = 0
	i64_max UInt64 := 9223372036854775807
	u64_max := i64_max * 2 + 1
	max_mag := if negative { i64_max + 1 } else { i64_max }

	while i < len {
		b := text[i]
		if b < 48 or b > 57 { return null }

		digit UInt64 := (b - 48).to_int().to_uint64() or 0
		if magnitude > (u64_max - digit) / 10 { return null }

		magnitude = magnitude * 10 + digit
		i += 1
	}

	if magnitude > max_mag { return null }

	return ParsedInt64(negative: negative, magnitude: magnitude)
}

fn parse_bounded_int(text Bytes) Int? {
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
	width Int
}

fn pad_width(endpoint Bytes, current Int) Int {
	len := endpoint.length()
	skip := if len != 0 and endpoint[0] == 45 { 1 } else { 0 }
	tail := len - skip
	if tail > 1 and endpoint[skip] == 48 and tail > current { return tail }

	return current
}

fn parse_range(fields List[Bytes]) RangeSpec? {
	first := fields[0]
	second := fields[1]
	var step UInt64 = 1

	if fields.length() == 3 {
		parsed_step := parse_uint64_int(fields[2])
		if parsed_step == null or parsed_step.magnitude == 0 { return null }

		step = parsed_step.magnitude
	}

	var low = 0
	var high = 0
	var alphabetic = false
	first_int := parse_bounded_int(first)
	second_int := parse_bounded_int(second)

	if first_int != null and second_int != null {
		low = first_int
		high = second_int
	} else {
		if first.length() != 1 or second.length() != 1 { return null }
		if not is_ascii_alpha(first[0]) or not is_ascii_alpha(second[0]) { return null }

		low = first[0].to_int()
		high = second[0].to_int()
		alphabetic = true
	}

	if (
		low < (-RANGE_LIMIT)
		or low > RANGE_LIMIT
		or high < (-RANGE_LIMIT)
		or high > RANGE_LIMIT
	) {
		return null
	}

	diff := if low > high { low - high } else { high - low }
	span UInt64 := diff.to_uint64() or 0
	if span / step > (MAX_BRACE_RANGE.to_uint64() or 0) { return null }

	var width = 0
	width = pad_width(first, width)
	width = pad_width(second, width)
	return RangeSpec(
		low: low,
		high: high,
		step: step,
		alphabetic: alphabetic,
		width: width,
	)
}

fn format_range_element(spec RangeSpec, n Int) Bytes {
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

	var idx = digits.length() - 1

	while idx >= 0 {
		out.append(digits[idx])
		idx -= 1
	}

	return out.build()
}

fn concat3(prefix, middle, suffix Bytes) Bytes {
	var out = BytesBuilder()
	out.reserve(prefix.length() + middle.length() + suffix.length())
	out.append_bytes(prefix)
	out.append_bytes(middle)
	out.append_bytes(suffix)
	return out.build()
}

fn expand_alternative(
	prefix,
	middle,
	suffix Bytes,
	depth Int,
	var out List[Bytes],
) Void! {
	whole := concat3(prefix, middle, suffix)
	expanded := expand_braces(whole, depth + 1)?
	if out.length() + expanded.length() > MAX_BRACE_RESULTS {
		return error(invalid_glob())
	}

	out.extend(expanded)
}

fn expand_range(pattern Bytes, open, close, depth Int) List[Bytes]! {
	inside := slice_bytes(pattern, open + 1, close)
	fields := split_dots(inside)
	if fields.length() < 2 or fields.length() > 3 { return error(invalid_glob()) }

	spec := parse_range(fields)
	if spec == null { return error(invalid_glob()) }

	prefix := slice_bytes(pattern, 0, open)
	suffix := slice_bytes(pattern, close + 1, pattern.length())
	var n = spec.low
	direction := if spec.low > spec.high { -1 } else { 1 }
	var out = List[Bytes]()

	while true {
		elem := format_range_element(spec, n)
		expand_alternative(prefix, elem, suffix, depth, out)?

		remaining := if direction > 0 { spec.high - n } else { n - spec.high }
		rem_u64 UInt64 := remaining.to_uint64() or 0
		if rem_u64 < spec.step { return ok(out) }

		step_i := spec.step.to_int() or 0
		n += direction * step_i
	}
}

fn expand_parts(pattern Bytes, open, close, depth Int, parts List[Bytes]) List[Bytes]! {
	prefix := slice_bytes(pattern, 0, open)
	suffix := slice_bytes(pattern, close + 1, pattern.length())
	var out = List[Bytes]()
	for part in parts {
		expand_alternative(prefix, part, suffix, depth, out)?
	}
	return ok(out)
}

fn expand_braces(pattern Bytes, depth Int) List[Bytes]! {
	if depth > MAX_NESTING { return error(invalid_glob()) }

	var from = 0

	while true {
		open := find_open_brace(pattern, from)
		if open < 0 { return ok([pattern.clone()]) }

		close := find_close_brace(pattern, open)
		if close == null { return error(invalid_glob()) }

		inside := slice_bytes(pattern, open + 1, close)
		parts := split_brace_parts(inside)
		if parts.length() > 1 {
			return expand_parts(pattern, open, close, depth, parts)
		}
		if contains_dots(inside) { return expand_range(pattern, open, close, depth) }

		from = close + 1
	}
}

// ---- Glob syntax tree ----

type ClassRange {
	low, high Int
}

enum AtomKind {
	Star
	Any
	Class
	Literal
	Group
}

type GlobAtom {
	kind AtomKind
	literal Int = 0
	negated Bool = false
	ranges List[ClassRange] = []
	group_kind Int = 0
	alternatives List[GlobSeq] = []
}

type GlobSeq {
	atoms List[GlobAtom]
}

fn class_end(chars List[Int], start, limit Int) Int? {
	var escaped = false

	for i in (start + 1)..limit {
		c := chars[i]

		if escaped {
			escaped = false
		} else if c == 92 {
			escaped = true
		} else if c == 93 {
			return i
		}
	}

	return null
}

type ClassMember {
	code, next Int
}

fn parse_class_member(chars List[Int], pos, tok_end Int) ClassMember? {
	if pos >= tok_end { return null }

	first := chars[pos]
	if first == 45 or first == 93 { return null }

	var at = pos

	if first == 92 {
		at += 1
		if at >= tok_end { return null }
	}

	code := chars[at]
	next := at + 1
	if next >= tok_end { return null }

	return ClassMember(code: code, next: next)
}

type ParsedAtom {
	atom GlobAtom
	used Int
}

fn parse_class(chars List[Int], start, limit Int) ParsedAtom! {
	end_idx := class_end(chars, start, limit)
	if end_idx == null { return error(invalid_glob()) }

	tok_end := end_idx + 1
	var pos = start + 1
	var negated = false

	if tok_end - start > 1 and (chars[pos] == 94 or chars[pos] == 33) {
		negated = true
		pos += 1
	}

	var ranges = List[ClassRange]()

	while true {
		if pos < tok_end and chars[pos] == 93 and not ranges.is_empty() { break }

		low_m := parse_class_member(chars, pos, tok_end)
		if low_m == null { return error(invalid_glob()) }

		pos = low_m.next

		var high = low_m.code

		if pos < tok_end and chars[pos] == 45 {
			high_m := parse_class_member(chars, pos + 1, tok_end)
			if high_m == null { return error(invalid_glob()) }

			pos = high_m.next
			high = high_m.code
		}

		ranges.append(ClassRange(low: low_m.code, high: high))
	}

	return ok(
		ParsedAtom(
			atom: GlobAtom(
				kind: AtomKind.Class,
				negated: negated,
				ranges: ranges,
			),
			used: tok_end - start,
		)
	)
}

fn is_group_start(chars List[Int], at, limit Int) Bool {
	if at + 1 >= limit { return false }

	c := chars[at]
	kind := c == 64 or c == 43 or c == 63 or c == 33 or c == 42
	return kind and chars[at + 1] == 40
}

fn group_end(chars List[Int], start, limit Int) Int? {
	var depth = 1

	for i in start..limit {
		c := chars[i]

		if c == 40 {
			depth += 1
		} else if c == 41 {
			depth -= 1
			if depth == 0 { return i }
		}
	}

	return null
}

fn parse_group(chars List[Int], start, limit, depth Int) ParsedAtom! {
	if depth >= MAX_NESTING { return error(invalid_glob()) }

	end_idx := group_end(chars, start + 2, limit)
	if end_idx == null { return error(invalid_glob()) }

	var alternatives = List[GlobSeq]()
	var nested = 0
	var alt_start = start + 2

	for i in (start + 2)..end_idx {
		c := chars[i]

		if c == 40 {
			nested += 1
		} else if c == 41 {
			nested -= 1
		} else if c == 124 and nested == 0 {
			alternatives.append(parse_sequence(chars, alt_start, i, depth + 1)?)
			alt_start = i + 1
		}
	}

	alternatives.append(parse_sequence(chars, alt_start, end_idx, depth + 1)?)
	return ok(
		ParsedAtom(
			atom: GlobAtom(
				kind: AtomKind.Group,
				group_kind: chars[start],
				alternatives: alternatives,
			),
			used: end_idx + 1 - start,
		)
	)
}

fn parse_atom(chars List[Int], start, limit, depth Int) ParsedAtom! {
	if is_group_start(chars, start, limit) {
		return parse_group(chars, start, limit, depth)
	}

	c := chars[start]
	if c == 91 { return parse_class(chars, start, limit) }
	if c == 42 { return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Star), used: 1)) }
	if c == 63 { return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Any), used: 1)) }

	if c == 92 {
		if start + 1 >= limit { return error(invalid_glob()) }
		return ok(
			ParsedAtom(
				atom: GlobAtom(
					kind: AtomKind.Literal,
					literal: chars[start + 1],
				),
				used: 2,
			)
		)
	}

	return ok(ParsedAtom(atom: GlobAtom(kind: AtomKind.Literal, literal: c), used: 1))
}

fn parse_sequence(chars List[Int], start, end_idx, depth Int) GlobSeq! {
	var atoms = List[GlobAtom]()
	var at = start

	while at < end_idx {
		parsed := parse_atom(chars, at, end_idx, depth)?
		at += parsed.used
		atoms.append(parsed.atom)
	}

	return ok(GlobSeq(atoms: atoms))
}

// ---- UTF-8 decoder matching path_glob.c ----

fn utf8_width(lead UInt8) Int {
	if lead >= 0xF0 { return 4 }
	if lead >= 0xE0 { return 3 }
	if lead >= 0xC0 { return 2 }

	return 1
}

fn decode_chars(text Bytes) List[Int] {
	len := text.length()
	if len == 0 { return [] }

	var out = List[Int]()
	var i = 0

	while i < len {
		lead := text[i]
		width := utf8_width(lead)

		if width == 1 {
			out.append(lead.to_int())
			i += 1
			continue
		}

		mask := msrt_bits_shift_right_unsigned(0xFF, width + 1)
		var c = msrt_bits_bit_and(lead.to_int(), mask)
		var valid = i + width <= len
		var k = 1

		while valid and k < width {
			b := text[i + k]
			valid = b >= 0x80 and b <= 0xBF
			c = msrt_bits_bit_or(
				msrt_bits_shift_left(c, 6),
				msrt_bits_bit_and(b.to_int(), 0x3F),
			)
			k += 1
		}

		if valid {
			out.append(c)
			i += width
		} else {
			out.append(0xFFFD)
			i += 1
		}
	}

	return out
}

// ---- Position bitset matcher ----

fn positions_new(n Int) Positions {
	words := n / 64 + 1
	if words <= 2 { return Positions(words: words) }

	var extra = List[Int]()
	var i = 2

	while i < words {
		extra.append(0)
		i += 1
	}

	return Positions(extra: extra, words: words)
}

type Positions {
	word0, word1 Int = 0
	extra List[Int] = []
	words Int = 0
}

fn Positions.get_word(w Int) Int {
	if w == 0 { return self.word0 }
	if w == 1 { return self.word1 }

	return self.extra[w - 2]
}

fn var Positions.set_word(w, value Int) Void {
	if w == 0 {
		self.word0 = value
		return
	}

	if w == 1 {
		self.word1 = value
		return
	}

	self.extra[w - 2] = value
}

fn var Positions.clear() Void {
	self.word0 = 0
	self.word1 = 0
	for i in 0..self.extra.length() {
		self.extra[i] = 0
	}
}

fn var Positions.insert(i Int) Void {
	w := i / 64

	if w < self.words {
		bit := msrt_bits_shift_left(1, i % 64)
		self.set_word(w, msrt_bits_bit_or(self.get_word(w), bit))
	}
}

fn var Positions.remove(i Int) Void {
	w := i / 64

	if w < self.words {
		mask := msrt_bits_bit_xor(msrt_bits_shift_left(1, i % 64), -1)
		self.set_word(w, msrt_bits_bit_and(self.get_word(w), mask))
	}
}

fn Positions.has(i Int) Bool {
	w := i / 64
	if w >= self.words { return false }

	shifted := msrt_bits_shift_right_unsigned(self.get_word(w), i % 64)
	return msrt_bits_bit_and(shifted, 1) == 1
}

fn Positions.first() Int {
	if self.word0 != 0 { return msrt_bits_trailing_zeros(self.word0) }
	if self.words > 1 and self.word1 != 0 {
		return 64 + msrt_bits_trailing_zeros(self.word1)
	}

	for i in 0..self.extra.length() {
		word := self.extra[i]
		if word != 0 { return (i + 2) * 64 + msrt_bits_trailing_zeros(word) }
	}

	return -1
}

fn var Positions.merge(other Positions) Void {
	if self.words > 0 and other.words > 0 {
		self.word0 = msrt_bits_bit_or(self.word0, other.word0)
	}
	if self.words > 1 and other.words > 1 {
		self.word1 = msrt_bits_bit_or(self.word1, other.word1)
	}

	limit := if self.extra.length() < other.extra.length() {
		self.extra.length()
	} else {
		other.extra.length()
	}
	for i in 0..limit {
		self.extra[i] = msrt_bits_bit_or(self.extra[i], other.extra[i])
	}
}

fn var Positions.assign(other Positions) Void {
	self.clear()
	self.merge(other)
}

fn class_matches(atom GlobAtom, c Int) Bool {
	var inside = false

	for r in atom.ranges {
		if r.low <= c and c <= r.high {
			inside = true
			break
		}
	}

	return inside != atom.negated
}

fn step_character(
	value List[Int],
	start,
	len Int,
	atom GlobAtom,
	from Positions,
	var next Positions,
) Void {
	for at in 0..len {
		if not from.has(at) { continue }

		c := value[start + at]
		accepted := (
			atom.kind == AtomKind.Any
			or (atom.kind == AtomKind.Literal and c == atom.literal)
			or (atom.kind == AtomKind.Class and class_matches(atom, c))
		)
		if accepted { next.insert(at + 1) }
	}
}

fn repeat_group(
	value List[Int],
	start,
	len Int,
	atom GlobAtom,
	accepted Positions,
	at Int,
	var next Positions,
) Void {
	var seen = positions_new(len)
	var pending = positions_new(len)
	var reached = positions_new(len)
	seen.insert(at)

	for e in 0..(len + 1) {
		if accepted.has(e) and not seen.has(e) {
			seen.insert(e)
			pending.insert(e)
		}
	}

	while true {
		pos := pending.first()
		if pos < 0 { break }

		pending.remove(pos)

		for alt in atom.alternatives {
			reached.clear()
			seq_ends(value, start, len, alt, pos, reached)

			for e in 0..(len + 1) {
				if not reached.has(e) { continue }

				next.insert(e)

				if not seen.has(e) {
					seen.insert(e)
					pending.insert(e)
				}
			}
		}
	}
}

fn step_group(
	value List[Int],
	start,
	len Int,
	atom GlobAtom,
	from Positions,
	var next Positions,
) Void {
	var accepted = positions_new(len)
	var reached = positions_new(len)

	for at in 0..(len + 1) {
		if not from.has(at) { continue }

		accepted.clear()

		for alt in atom.alternatives {
			reached.clear()
			seq_ends(value, start, len, alt, at, reached)
			accepted.merge(reached)
		}

		if atom.group_kind == 33 {
			for e in at..(len + 1) {
				if not accepted.has(e) { next.insert(e) }
			}
			continue
		}

		next.merge(accepted)
		if atom.group_kind == 63 or atom.group_kind == 42 {
			next.insert(at)
		}
		if atom.group_kind == 43 or atom.group_kind == 42 {
			repeat_group(value, start, len, atom, accepted, at, next)
		}
	}
}

fn step_atom(
	value List[Int],
	start,
	len Int,
	atom GlobAtom,
	from Positions,
	var next Positions,
) Void {
	match atom.kind {
		Star => {
			first := from.first()
			if first >= 0 {
				for at in first..(len + 1) {
					next.insert(at)
				}
			}
		}
		Group => step_group(value, start, len, atom, from, next)
		Any => step_character(value, start, len, atom, from, next)
		Class => step_character(value, start, len, atom, from, next)
		Literal => step_character(value, start, len, atom, from, next)
	}
}

fn seq_ends(
	value List[Int],
	start,
	len Int,
	seq GlobSeq,
	from_pos Int,
	var out Positions,
) Void {
	var first = positions_new(len)
	var second = positions_new(len)
	first.insert(from_pos)

	var use_first = true

	for atom in seq.atoms {
		if use_first {
			if first.first() < 0 { break }

			second.clear()
			step_atom(value, start, len, atom, first, second)
		} else {
			if second.first() < 0 { break }

			first.clear()
			step_atom(value, start, len, atom, second, first)
		}

		use_first = not use_first
	}

	if use_first {
		out.assign(first)
	} else {
		out.assign(second)
	}
}

fn matches_whole(value List[Int], start, len Int, seq GlobSeq) Bool {
	var ends = positions_new(len)
	seq_ends(value, start, len, seq, 0, ends)
	return ends.has(len)
}

// ---- Compiled glob & path matching ----

type GlobSegment {
	double_star, leading_dot Bool
	seq GlobSeq
}

type GlobAlternative {
	segments List[GlobSegment]
}

// Compiled form of a glob pattern.
export type CompiledGlob {
	windows Bool
	alternatives List[GlobAlternative]
}

fn parse_segment(text Bytes) GlobSegment! {
	len := text.length()
	double_star := len == 2 and text[0] == 42 and text[1] == 42
	leading_dot := len != 0 and text[0] == 46
	if double_star {
		return ok(
			GlobSegment(
				double_star: true,
				leading_dot: false,
				seq: GlobSeq(atoms: []),
			)
		)
	}

	chars := decode_chars(text)
	seq := parse_sequence(chars, 0, chars.length(), 0)?
	return ok(GlobSegment(double_star: false, leading_dot: leading_dot, seq: seq))
}

fn parse_alternative(text Bytes) GlobAlternative! {
	var segments = List[GlobSegment]()
	var start = 0
	len := text.length()

	for i in 0..(len + 1) {
		if i != len and text[i] != 47 { continue }

		segments.append(parse_segment(slice_bytes(text, start, i))?)
		start = i + 1
	}

	return ok(GlobAlternative(segments: segments))
}

// Compiles a glob pattern under the chosen dialect's separator rules.
export fn compile_glob_raw(windows Bool, pattern String) CompiledGlob! {
	if (
		pattern.view_bytes().length() > MAX_PATTERN_BYTES
		or has_nul_byte(pattern.view_bytes())
	) {
		return error(invalid_glob())
	}

	slashed := slash_bytes(pattern, windows)
	expanded := expand_braces(slashed, 0)?
	var alternatives = List[GlobAlternative]()
	for item in expanded {
		alternatives.append(parse_alternative(item)?)
	}
	return ok(CompiledGlob(windows: windows, alternatives: alternatives))
}

type PathParts {
	chars List[Int]
	starts List[Int]
	ends List[Int]
}

fn split_parts(text Bytes) PathParts {
	chars := decode_chars(text)
	var starts = List[Int]()
	var ends = List[Int]()
	var start = 0

	for i in 0..chars.length() {
		if chars[i] == 47 {
			starts.append(start)
			ends.append(i)
			start = i + 1
		}
	}

	starts.append(start)
	ends.append(chars.length())
	return PathParts(chars: chars, starts: starts, ends: ends)
}

fn part_is_dotted(parts PathParts, j Int) Bool {
	start := parts.starts[j - 1]
	return start < parts.ends[j - 1] and parts.chars[start] == 46
}

fn step_segment(
	parts PathParts,
	segment GlobSegment,
	previous Positions,
	var next Positions,
) Void {
	n := parts.starts.length()

	if segment.double_star {
		if previous.has(0) { next.insert(0) }
		for j in 1..(n + 1) {
			if previous.has(j) or (next.has(j - 1) and not part_is_dotted(parts, j)) {
				next.insert(j)
			}
		}
		return
	}

	for j in 1..(n + 1) {
		open := (
			previous.has(j - 1)
			and (not part_is_dotted(parts, j) or segment.leading_dot)
		)
		from := parts.starts[j - 1]
		if (
			open
			and matches_whole(
				parts.chars,
				from,
				parts.ends[j - 1] - from,
				segment.seq,
			)
		) {
			next.insert(j)
		}
	}
}

fn match_alternative(parts PathParts, alternative GlobAlternative) Bool {
	n := parts.starts.length()
	var first = positions_new(n)
	var second = positions_new(n)
	first.insert(0)

	var use_first = true

	for segment in alternative.segments {
		if use_first {
			second.clear()
			step_segment(parts, segment, first, second)
		} else {
			first.clear()
			step_segment(parts, segment, second, first)
		}

		use_first = not use_first
	}

	if use_first { return first.has(n) }

	return second.has(n)
}

// Tests one lexical path against a compiled glob pattern.
export fn match_glob_raw(compiled CompiledGlob, path String) Bool! {
	if has_nul_byte(path.view_bytes()) { return error(invalid_glob()) }

	normalized := slash_bytes(path, compiled.windows)
	parts := split_parts(normalized)
	for alternative in compiled.alternatives {
		if match_alternative(parts, alternative) { return ok(true) }
	}
	return ok(false)
}

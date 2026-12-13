import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	NO_POS from "@std/internal/runtime/count.ms",
	ascii_json_space, hex_value from "@std/internal/text/ascii.ms",
	first_string_special from "@std/internal/text/scan.ms",
	append_utf8 from "@std/internal/text/utf8.ms",
)

// Byte-level JSON lexing: whitespace, strings with escapes, and numbers.

export type Scanner {
	n, pos, count, max_depth, max_values UInt
	limit_hit, duplicate Bool
	open List[Int]
}

type UPair {
	pos UInt
	cp Int
}

// The value of the four hex digits at `at`, or null when they are not all there.
fn parse_hex4(raw &Bytes, n, at UInt) Int? {
	if at + 4 > n { return null }

	var v = 0
	var i = at

	while i < at + 4 {
		d := hex_value(raw.get(i).to_int())
		if d < 0 { return null }

		v = (v << 4) | d
		i += 1
	}

	return v
}

// The low half of a surrogate pair that must follow the high half ending at `pos`, or
// null.
fn low_surrogate(raw &Bytes, n, pos UInt) Int? {
	if pos + 2 >= n or raw.get(pos + 1) != b'\\' or raw.get(pos + 2) != b'u' {
		return null
	}

	lo := parse_hex4(raw, n, pos + 3)
	if lo == null or lo < 0xDC00 or lo > 0xDFFF { return null }

	return lo
}

// Decodes the `\u` escape whose `u` is at `u_pos`; `pos` is its last byte. Null when
// invalid.
fn decode_u_pair(raw &Bytes, n, u_pos UInt) UPair? {
	u := parse_hex4(raw, n, u_pos + 1)
	if u == null or (u >= 0xDC00 and u <= 0xDFFF) { return null }

	pos := u_pos + 4
	if u < 0xD800 or u > 0xDBFF { return UPair(pos: pos, cp: u) }

	lo := low_surrogate(raw, n, pos)
	if lo == null { return null }

	return UPair(pos: pos + 6, cp: 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00))
}

// The index of the escaped byte after the backslash at `i` (past a whole `\u` escape's
// last byte), or `NO_POS` when the escape is malformed.
fn skip_escape(raw &Bytes, n, i UInt) UInt {
	j := i + 1
	if j >= n { return NO_POS }
	if raw.get(j) != b'u' { return j }

	pair := decode_u_pair(raw, n, j)
	if pair == null { return NO_POS }

	return pair.pos
}

export fn unicode_valid(raw &Bytes, n UInt) Bool {
	var in_s = false
	var i UInt = 0

	while i < n {
		c := raw.get(i)

		if c == b'"' {
			in_s = not in_s
		} else if in_s and c == b'\\' {
			i = skip_escape(raw, n, i)
			if i == NO_POS { return false }
		}

		i += 1
	}

	return true
}

export fn skip_space(raw &Bytes, var sc &Scanner) Void {
	while sc.pos < sc.n {
		c := raw.get(sc.pos)

		if ascii_json_space(c.to_int()) {
			sc.pos += 1
		} else {
			return
		}
	}
}

fn find_special_str(raw &Bytes, n, start UInt) UInt {
	found := first_string_special(raw, n, start)
	return if found < n { found } else { NO_POS }
}

// The byte a `\` escape of `e` stands for when it is a single-character escape, else
// null.
fn simple_escape(e UInt8) UInt8? {
	return match e {
		b'"' => b'"'
		b'\\' => b'\\'
		b'/' => b'/'
		b'b' => b'\x08'
		b'f' => b'\x0c'
		b'n' => b'\n'
		b'r' => b'\r'
		b't' => b'\t'
		_ => null
	}
}

// Applies the escape whose first byte is at `sc.pos`, appending its text to `out`.
fn apply_escape(raw &Bytes, var sc &Scanner, var out &BytesBuilder) Bool {
	e := raw.get(sc.pos)

	if e == b'u' {
		pr := decode_u_pair(raw, sc.n, sc.pos)
		if pr == null { return false }

		sc.pos = pr.pos + 1
		append_utf8(out, pr.cp)
		return true
	}

	b := simple_escape(e)
	if b == null { return false }

	sc.pos += 1
	out.append(b)
	return true
}

// The slow path of `read_string`: `end` is the first byte at or after `start` that is
// special, and it is not the closing quote.
fn read_escaped(raw &Bytes, var sc &Scanner, start, end UInt) String? {
	var out = BytesBuilder()
	if end > start { out.append_bytes(raw.view(start, end)) }

	var at = end

	while true {
		ch := raw.get(at)

		if ch == b'"' {
			sc.pos = at + 1
			return out.drain().decode_utf8() or ""
		}

		if ch != b'\\' { return null }

		sc.pos = at + 1
		if sc.pos >= sc.n or not apply_escape(raw, sc, out) { return null }

		nxt := find_special_str(raw, sc.n, sc.pos)
		if nxt == NO_POS { return null }

		if nxt > sc.pos { out.append_bytes(raw.view(sc.pos, nxt)) }
		at = nxt
	}
}

// Reads the string whose opening quote is at `sc.pos`.
export fn read_string(text &String, raw &Bytes, var sc &Scanner) String? {
	start := sc.pos + 1
	end := find_special_str(raw, sc.n, start)
	if end == NO_POS { return null }
	if raw.get(end) != b'"' { return read_escaped(raw, sc, start, end) }

	sc.pos = end + 1
	return text.slice(start, end)
}

// The index after the run of ASCII digits starting at `start`.
export fn digits_end(raw &Bytes, n, start UInt) UInt {
	var i = start

	while i < n {
		c := raw.get(i)
		if c < b'0' or c > b'9' { break }

		i += 1
	}

	return i
}

export fn byte_is(raw &Bytes, n, i UInt, c Int) Bool {
	return i < n and raw.get(i).to_int() == c
}

export fn sign_end(raw &Bytes, n, i UInt) UInt {
	if i < n and (raw.get(i) == b'+' or raw.get(i) == b'-') { return i + 1 }
	return i
}

// Where the JSON number at `start` ends and whether it is well formed; on failure `end`
// is where the scan stopped.
type NumberScan {
	end UInt
	ok Bool
}

export fn number_scan(raw &Bytes, n, start UInt) NumberScan {
	var i = if byte_is(raw, n, start, 45) { start + 1 } else { start }

	if byte_is(raw, n, i, 48) {
		i += 1
	} else {
		end := digits_end(raw, n, i)
		if end == i { return NumberScan(end: i, ok: false) }

		i = end
	}

	if byte_is(raw, n, i, 46) {
		end := digits_end(raw, n, i + 1)
		if end == i + 1 { return NumberScan(end: end, ok: false) }

		i = end
	}

	if not (byte_is(raw, n, i, 101) or byte_is(raw, n, i, 69)) {
		return NumberScan(end: i, ok: true)
	}

	digits := sign_end(raw, n, i + 1)
	end := digits_end(raw, n, digits)
	return NumberScan(end: end, ok: end > digits)
}

// Scans a number at `sc.pos`; on failure `sc.pos` is where the scan stopped.
export fn scan_number(raw &Bytes, var sc &Scanner) Bool {
	scan := number_scan(raw, sc.n, sc.pos)
	sc.pos = scan.end
	return scan.ok
}

export fn starts_with_bytes(raw &Bytes, n, pos UInt, target &String) Bool {
	tb := target.view_bytes()
	tn := tb.length()
	if pos + tn > n { return false }

	var i UInt = 0

	while i < tn {
		if raw.get(pos + i) != tb.get(i) { return false }

		i += 1
	}

	return true
}

type U64Res {
	ok, neg Bool
	mag UInt64
}

export fn parse_u64_span(s &String) U64Res {
	raw := s.view_bytes()
	n := raw.length()
	var i UInt = 0
	var neg = false

	if i < n {
		c0 := raw.get(i).to_int()

		if c0 == 43 or c0 == 45 {
			neg = c0 == 45
			i += 1
		}
	}

	if i == n { return U64Res(ok: false, neg: false, mag: 0) }

	max_u UInt64 := 18446744073709551615
	ten UInt64 := 10
	var v UInt64 = 0

	while i < n {
		c := raw.get(i).to_int()
		if c < 48 or c > 57 { return U64Res(ok: false, neg: false, mag: 0) }

		d := (c - 48).to_uint64() or 0
		if v > (max_u - d) / ten { return U64Res(ok: false, neg: false, mag: 0) }

		v = v * ten + d
		i += 1
	}

	return U64Res(ok: true, neg: neg, mag: v)
}

export fn parse_i64_span(s &String) Int? {
	r := parse_u64_span(s)
	if not r.ok { return null }

	max_pos UInt64 := 9223372036854775807
	min_mag UInt64 := 9223372036854775808
	lim := if r.neg { min_mag } else { max_pos }
	if r.mag > lim { return null }

	if r.neg {
		if r.mag == min_mag { return -9223372036854775807 - 1 }
		return -(r.mag.to_int() or 0)
	}

	return r.mag.to_int() or 0
}

// The index after a valid exponent starting at `i`, `i` when there is none, or `NO_POS`
// when an exponent marker has no digits.
fn exponent_end(raw &Bytes, n, i UInt) UInt {
	if not (byte_is(raw, n, i, 101) or byte_is(raw, n, i, 69)) { return i }

	s := sign_end(raw, n, i + 1)
	e := digits_end(raw, n, s)
	return if e > s { e } else { NO_POS }
}

// Whether `s` is `[+-]digits[.digits][e[+-]digits]` with at least one mantissa digit.
export fn valid_float_text(s &String) Bool {
	raw := s.view_bytes()
	n := raw.length()
	start := sign_end(raw, n, 0)
	int_end := digits_end(raw, n, start)
	var j = int_end
	var frac UInt = 0

	if byte_is(raw, n, j, 46) {
		j = digits_end(raw, n, j + 1)
		frac = j - int_end - 1
	}

	if int_end - start + frac == 0 { return false }

	return exponent_end(raw, n, j) == n
}

// Byte-level JSON lexing: whitespace, strings with escapes, and numbers.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	hex_value from "@std/internal/text/ascii.ms",
	append_utf8 from "@std/internal/text/utf8.ms",
)

export type Scanner {
	n, pos, count, max_depth, max_values UInt
	limit_hit, duplicate Bool
	open List[Int]
}

export type StrRead {
	ok Bool
	value String
}

// Marks a missing position; compared only with `==` and `!=`.
NO_POS UInt := 18446744073709551615

type UPair {
	pos UInt
	cp Int
}

fn parse_hex4(raw &Bytes, n, at UInt) Int {
	if at + 4 > n { return -1 }

	var v = 0
	var i = at

	while i < at + 4 {
		d := hex_value(raw.get(i).to_int())
		if d < 0 { return -1 }

		v = (v << 4) | d
		i += 1
	}

	return v
}

// The low half of a surrogate pair that must follow the high half ending at `pos`, or
// -1.
fn low_surrogate(raw &Bytes, n, pos UInt) Int {
	if (
		pos + 2 >= n or raw.get(pos + 1).to_int() != 92
		or raw.get(pos + 2).to_int() != 117
	) {
		return -1
	}

	lo := parse_hex4(raw, n, pos + 3)
	if lo < 0xDC00 or lo > 0xDFFF { return -1 }

	return lo
}

// Decodes the `\u` escape whose `u` is at `u_pos`; `pos` is its last byte, or `NO_POS`
// when invalid.
fn decode_u_pair(raw &Bytes, n, u_pos UInt) UPair {
	bad := UPair(pos: NO_POS, cp: 0)
	u := parse_hex4(raw, n, u_pos + 1)
	if u < 0 or (u >= 0xDC00 and u <= 0xDFFF) { return bad }

	pos := u_pos + 4
	if u < 0xD800 or u > 0xDBFF { return UPair(pos: pos, cp: u) }

	lo := low_surrogate(raw, n, pos)
	if lo < 0 { return bad }

	return UPair(pos: pos + 6, cp: 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00))
}

// The index of the escaped byte after the backslash at `i` (past a whole `\u` escape's
// last byte), or `NO_POS` when the escape is malformed.
fn skip_escape(raw &Bytes, n, i UInt) UInt {
	j := i + 1
	if j >= n { return NO_POS }
	if raw.get(j).to_int() != 117 { return j }

	return decode_u_pair(raw, n, j).pos
}

export fn unicode_valid(raw &Bytes, n UInt) Bool {
	var in_s = false
	var i UInt = 0

	while i < n {
		c := raw.get(i).to_int()

		if c == 34 {
			in_s = not in_s
		} else if in_s and c == 92 {
			i = skip_escape(raw, n, i)
			if i == NO_POS { return false }
		}

		i += 1
	}

	return true
}

export fn skip_space(raw &Bytes, var sc &Scanner) Void {
	while sc.pos < sc.n {
		c := raw.get(sc.pos).to_int()

		if c == 32 or c == 10 or c == 13 or c == 9 {
			sc.pos += 1
		} else {
			return
		}
	}
}

fn find_special_str(raw &Bytes, n, start UInt) UInt {
	var i = start

	while i < n {
		c := raw.get(i).to_int()
		if c < 32 or c == 34 or c == 92 { return i }

		i += 1
	}

	return NO_POS
}

// The byte a `\` escape of `e` stands for when it is a single-character escape, else
// -1.
fn simple_escape(e Int) Int {
	if e == 34 or e == 92 or e == 47 { return e }
	if e == 98 { return 8 }
	if e == 102 { return 12 }
	if e == 110 { return 10 }
	if e == 114 { return 13 }
	if e == 116 { return 9 }

	return -1
}

// Applies the escape whose first byte is at `sc.pos`, appending its text to `out`.
fn apply_escape(raw &Bytes, var sc &Scanner, var out &BytesBuilder) Bool {
	e := raw.get(sc.pos).to_int()

	if e == 117 {
		pr := decode_u_pair(raw, sc.n, sc.pos)
		if pr.pos == NO_POS { return false }

		sc.pos = pr.pos + 1
		append_utf8(out, pr.cp)
		return true
	}

	b := simple_escape(e)
	if b < 0 { return false }

	sc.pos += 1
	out.append(b.to_uint8() or 0)
	return true
}

// The slow path of `read_string`: `end` is the first byte at or after `start` that is
// special, and it is not the closing quote.
fn read_escaped(raw &Bytes, var sc &Scanner, start, end UInt) StrRead {
	bad := StrRead(ok: false, value: "")
	var out = BytesBuilder()
	if end > start { out.append_bytes(raw.view(start, end)) }

	var at = end

	while true {
		ch := raw.get(at).to_int()

		if ch == 34 {
			sc.pos = at + 1
			return StrRead(ok: true, value: out.drain().decode_utf8() or "")
		}

		if ch != 92 { return bad }

		sc.pos = at + 1
		if sc.pos >= sc.n or not apply_escape(raw, sc, out) { return bad }

		nxt := find_special_str(raw, sc.n, sc.pos)
		if nxt == NO_POS { return bad }

		if nxt > sc.pos { out.append_bytes(raw.view(sc.pos, nxt)) }
		at = nxt
	}
}

// Reads the string whose opening quote is at `sc.pos`.
export fn read_string(text &String, raw &Bytes, var sc &Scanner) StrRead {
	start := sc.pos + 1
	end := find_special_str(raw, sc.n, start)
	if end == NO_POS { return StrRead(ok: false, value: "") }
	if raw.get(end).to_int() != 34 { return read_escaped(raw, sc, start, end) }

	sc.pos = end + 1
	return StrRead(ok: true, value: text.slice(start, end))
}

// The index after the run of ASCII digits starting at `start`.
export fn digits_end(raw &Bytes, n, start UInt) UInt {
	var i = start

	while i < n {
		c := raw.get(i).to_int()
		if c < 48 or c > 57 { break }

		i += 1
	}

	return i
}

export fn byte_is(raw &Bytes, n, i UInt, c Int) Bool {
	return i < n and raw.get(i).to_int() == c
}

export fn sign_end(raw &Bytes, n, i UInt) UInt {
	if byte_is(raw, n, i, 43) or byte_is(raw, n, i, 45) { return i + 1 }
	return i
}

// Where the JSON number at `start` ends and whether it is well formed; on failure `end`
// is where the scan stopped.
export type NumberScan {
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

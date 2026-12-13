import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",

	to_u8 from "@std/internal/c/int.ms",
	ascii_lower, ascii_upper from "@std/internal/text/ascii.ms",
)

export CANON_UPPER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 65, 66, 67, 68, 69, 70, 71, 72, 73,
	74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84, 85, 86, 87, 88, 89, 90, 0, 0, 0, 94, 95,
	96, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 80, 81, 82, 83, 84,
	85, 86, 87, 88, 89, 90, 0, 124, 0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0
]
export CANON_LOWER List[UInt8] := [
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 33, 0, 35, 36, 37, 38, 39, 0, 0, 42, 43, 0, 45, 46, 0, 48, 49, 50,
	51, 52, 53, 54, 55, 56, 57, 0, 0, 0, 0, 0, 0, 0, 97, 98, 99, 100, 101, 102, 103,
	104, 105, 106, 107, 108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120,
	121, 122, 0, 0, 0, 94, 95, 96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107,
	108, 109, 110, 111, 112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 0, 124,
	0, 126, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
]

export fn header_token_byte(b Int) Bool {
	return b >= 0 and b < 256 and CANON_LOWER[b] != 0
}

export fn header_valid_name_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 or off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		if CANON_LOWER[b[i].to_int()] == 0 { return false }

		i += 1
	}

	return true
}

export fn header_valid_name(hold b &Bytes) Bool {
	return header_valid_name_range(b, 0, b.length())
}

export fn header_valid_value_range(hold b &Bytes, off, len UInt) Bool {
	if len == 0 { return true }
	if off + len > b.length() { return false }

	var i UInt = off
	end UInt := off + len

	while i < end {
		c := b[i]
		if (c < b' ' and c != b'\t') or c == b'\x7f' { return false }

		i += 1
	}

	return true
}

export fn header_eq_ci_range(hold a &Bytes, aoff, alen UInt, hold b &Bytes) Bool {
	blen UInt := b.length()
	if alen != blen or aoff + alen > a.length() { return false }

	var i UInt = 0

	while i < alen {
		ai := a[aoff + i].to_int()
		bi := b[i].to_int()
		ca := CANON_LOWER[ai].to_int()
		cb := CANON_LOWER[bi].to_int()
		if ca != cb or ca == 0 {
			if ascii_lower(ai) != ascii_lower(bi) { return false }
		}
		i += 1
	}

	return true
}

export fn header_eq_ci(hold a &Bytes, b &String) Bool {
	return header_eq_ci_range(a, 0, a.length(), b.view_bytes())
}

// Header values must be free of control bytes and valid UTF-8.
export fn header_valid_text(hold value &Bytes) Bool {
	return header_valid_value_range(value, 0, value.length()) and is_valid(value)
}

// Title-cases a token name (`content-type` -> `Content-Type`); other names pass
// through.
export fn header_canonical_name(name &Bytes) String {
	if not header_valid_name(name) { return name.decode_utf8() or "" }

	var out = BytesBuilder()
	out.reserve(name.length())
	header_append_canonical(out, name, 0, name.length())
	return out.build().decode_utf8() or ""
}

// The text with its ASCII letters lowercased. Lowercasing other scalars is not wanted:
// a name that changes length (the Kelvin sign becomes `k`) is returned as it is, and no
// header name matches it.
export fn header_ascii_lower_text(text &String) String {
	lowered := text.lower()
	if lowered.length() != text.length() { return text.clone() }

	return lowered
}

export fn header_append_canonical(
	var out &BytesBuilder, hold src &Bytes, off, len UInt
) Void {
	if len == 0 or off + len > src.length() { return }

	var upper = true
	var i UInt = off
	end UInt := off + len

	while i < end {
		raw := src[i]
		bi := raw.to_int()
		mapped := if upper { CANON_UPPER[bi] } else { CANON_LOWER[bi] }

		if mapped != 0 {
			out.append(mapped)
		} else {
			out.append(
				to_u8(
					if upper {
						ascii_upper(bi)
					} else {
						ascii_lower(bi)
					}
				)
			)
		}

		upper = raw == b'-'
		i += 1
	}
}

// The first index of `data[from..to]` that is not a blank (space or tab), or `to`.
export fn skip_blanks(hold data &Bytes, from, to UInt) UInt {
	var at = from
	while at < to and (data[at] == b' ' or data[at] == b'\t') {
		at += 1
	}
	return at
}

// The end of `data[from..to]` before its trailing blanks (spaces and tabs).
export fn trim_blanks_end(hold data &Bytes, from, to UInt) UInt {
	var end = to
	while end > from and (data[end - 1] == b' ' or data[end - 1] == b'\t') {
		end -= 1
	}
	return end
}

// `data` without blanks (spaces and tabs) at its ends.
export fn trim_blanks(data &Bytes) Bytes {
	start := skip_blanks(data, 0, data.length())
	return data.view(start, trim_blanks_end(data, start, data.length())).clone()
}

// One header line of a request head: where its name and its trimmed value are, and
// where the next line starts.
type HeadLine {
	name_off, name_len, value_off, value_len, next UInt
}

// The header line of the request head `head` that starts at `pos`, or null at the end
// of the head. Lines were checked when the head was parsed.
export fn head_line(hold head &Bytes, pos UInt) HeadLine? {
	if pos >= head.length() { return null }

	end := head.index_of_byte(b'\n', pos) or head.length()
	colon := head.index_of_byte(b':', pos) or end
	if colon >= end { return null }

	var value_end = if head[end - 1] == b'\r' { end - 1 } else { end }
	value_off := skip_blanks(head, colon + 1, value_end)
	value_end = trim_blanks_end(head, value_off, value_end)
	return HeadLine(
		name_off: pos, name_len: colon - pos, value_off: value_off,
		value_len: value_end - value_off, next: end + 1
	)
}

// Where the header lines of the request head `head` start: after the request line.
export fn head_first_line(hold head &Bytes) UInt {
	return (head.index_of_byte(b'\n', 0) or head.length()) + 1
}

// The index of the first `\r\n` at or after `start`, or null.
export fn find_crlf(buf &Bytes, start UInt) UInt? {
	var at = start

	while true {
		cr := buf.index_of_byte(b'\r', at)
		if cr == null or cr + 1 >= buf.length() { return null }
		if buf[cr + 1] == b'\n' { return cr }

		at = cr + 1
	}
}

// Parses a 3-digit HTTP status code at `line[from..from + 3]`, followed by a space or
// the end of the line.
export fn parse_status_code(line &Bytes, from UInt) Int? {
	if from + 3 > line.length() { return null }
	if from + 3 < line.length() and line[from + 3] != b' ' { return null }

	var value = 0

	for i in from..(from + 3) {
		b := line[i]
		if b < b'0' or b > b'9' { return null }

		value = value * 10 + (b - b'0').to_int()
	}

	return value
}

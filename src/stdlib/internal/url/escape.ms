// Percent-escaping and byte-level URL rules, by the RFC 3986 rules.
//
// Text is held as bytes because it may be invalid UTF-8 after unescaping.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	ascii_alnum, ascii_lower, hex_upper_char,
	hex_value from "@std/internal/text/ascii.ms",
)

// The URL part an escape applies to; each part leaves different punctuation as it is.
export enum EscapeMode {
	Path
	Segment
	Host
	Zone
	UserInfo
	Query
	Fragment
}

// The punctuation `mode` leaves as it is. Letters, digits and `-._~` are never
// escaped; the query mode escapes everything else.
fn safe_punctuation(mode EscapeMode) String {
	return match mode {
		Path => "$&+=,/:;@"
		Segment => "$&+=:@"
		Host => "!\"$&'()*+,:;<=>[]"
		Zone => "!\"$&'()*+,:;<=>[]"
		UserInfo => "$&+=,;"
		Query => ""
		Fragment => "!$&()*+,/:;=?@"
	}
}

// Whether `byte` is one of the bytes of `set`.
fn in_set(set &String, byte Int) Bool {
	return set.view_bytes().index_of_byte(byte.to_uint8_wrapping(), 0) != null
}

// Whether byte c is percent-escaped in `mode`.
export fn should_escape(c Int, mode EscapeMode) Bool {
	if c >= 128 { return true }
	if ascii_alnum(c) or in_set("-._~", c) { return false }

	return not in_set(safe_punctuation(mode), c)
}

export fn escape(text &Bytes, mode EscapeMode) Bytes {
	var plain = true

	for i in 0..text.length() {
		c := text.get(i).to_int()

		if should_escape(c, mode) {
			plain = false
			break
		}
	}

	if plain { return text.clone() }

	var out = BytesBuilder()

	for i in 0..text.length() {
		c := text.get(i).to_int()

		if c == 32 and mode == EscapeMode.Query {
			out.append(43)
		} else if should_escape(c, mode) {
			out.append(37)
			out.append(hex_upper_char(c / 16))
			out.append(hex_upper_char(c % 16))
		} else {
			out.append(c.to_uint8_wrapping())
		}
	}

	return out.build()
}

// Whether the escape at `text[i..i + 3]`, already well formed, is allowed in `mode`.
fn escape_allowed(text &Bytes, i UInt, mode EscapeMode) Bool {
	high := hex_value(text.get(i + 1).to_int())
	percent25 := text.get(i + 1).to_int() == 50 and text.get(i + 2).to_int() == 53
	if mode == EscapeMode.Host and high < 8 and not percent25 { return false }

	if mode == EscapeMode.Zone {
		value := high * 16 + hex_value(text.get(i + 2).to_int())
		if not percent25 and value != 32 and should_escape(value, EscapeMode.Host) {
			return false
		}
	}

	return true
}

// Whether the `%` at `text[i]` starts a complete escape that `mode` allows.
fn escape_valid(text &Bytes, i UInt, mode EscapeMode) Bool {
	if i + 2 >= text.length() { return false }
	if hex_value(text.get(i + 1).to_int()) < 0 { return false }
	if hex_value(text.get(i + 2).to_int()) < 0 { return false }

	return escape_allowed(text, i, mode)
}

// How many bytes the text at `text[i]` takes when it is valid in `mode`: 3 for an
// escape, 1 for a byte, 0 when it is malformed or a host byte the mode forbids.
fn unit_width(text &Bytes, i UInt, mode EscapeMode) UInt {
	c := text.get(i).to_int()
	if c == 37 { return if escape_valid(text, i, mode) { 3 } else { 0 } }

	host := mode == EscapeMode.Host or mode == EscapeMode.Zone
	return if host and c < 128 and should_escape(c, mode) { 0 } else { 1 }
}

// Whether `text` holds only valid escapes and bytes in `mode`.
fn units_valid(text &Bytes, mode EscapeMode) Bool {
	var i UInt = 0

	while i < text.length() {
		width := unit_width(text, i, mode)
		if width == 0 { return false }

		i += width
	}

	return true
}

// Rewrites the escapes in text already checked by `units_valid`; a query `+` is a
// space.
fn decode_units(text &Bytes, mode EscapeMode) Bytes {
	var out = BytesBuilder()
	var i UInt = 0

	while i < text.length() {
		c := text.get(i).to_int()
		var byte = c
		var width UInt = 1

		if c == 37 {
			byte = (
				hex_value(text.get(i + 1).to_int()) * 16
				+ hex_value(text.get(i + 2).to_int())
			)
			width = 3
		} else if c == 43 and mode == EscapeMode.Query {
			byte = 32
		}

		out.append(byte.to_uint8_wrapping())
		i += width
	}

	return out.build()
}

// Unescapes `text`: null for a malformed escape or a byte the mode forbids.
export fn unescape(text &Bytes, mode EscapeMode) Bytes? {
	rewrite := (
		text.index_of_byte(37, 0) != null
		or (mode == EscapeMode.Query and text.index_of_byte(43, 0) != null)
	)

	// Nothing to validate or rewrite without `%`, a query `+` or a host byte to check.
	if not rewrite and mode != EscapeMode.Host and mode != EscapeMode.Zone {
		return text.clone()
	}
	if not units_valid(text, mode) { return null }
	if not rewrite { return text.clone() }

	return decode_units(text, mode)
}

// The bytes `data[start..stop]`.
export fn sub(data &Bytes, start, stop UInt) Bytes {
	if start > stop or stop > data.length() { return empty() }
	return data.view(start, stop).clone()
}

export fn empty() Bytes {
	return "".to_bytes()
}

// The index of the last `byte` in `data`, or null.
export fn last_index(data &Bytes, byte Int) UInt? {
	var i = data.length()

	while i > 0 {
		i -= 1
		if data.get(i).to_int() == byte { return i }
	}

	return null
}

export fn starts_with(data &Bytes, prefix &String) Bool {
	return data.starts_with(prefix.view_bytes())
}

export fn has_control(data &Bytes) Bool {
	for i in 0..data.length() {
		c := data.get(i).to_int()
		if c < 32 or c == 127 { return true }
	}

	return false
}

// Whether `port` is empty or `:` and digits.
export fn valid_optional_port(port &Bytes) Bool {
	if port.is_empty() { return true }
	if port.get(0).to_int() != 58 { return false }

	for i in 1..port.length() {
		c := port.get(i).to_int()
		if c < 48 or c > 57 { return false }
	}

	return true
}

export fn is_canonical(text &Bytes, mode EscapeMode) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if c == 37 or should_escape(c, mode) { return false }
	}

	return true
}

export fn valid_encoded(text &Bytes, mode EscapeMode) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if not in_set("!%:@[]$&'()*+,", c) and should_escape(c, mode) { return false }
	}

	return true
}

export fn count_byte(data &Bytes, byte Int) UInt {
	var count UInt = 0
	for i in 0..data.length() {
		if data.get(i).to_int() == byte { count += 1 }
	}
	return count
}

export fn is_star(data &Bytes) Bool {
	return data.length() == 1 and data.get(0).to_int() == 42
}

// 1 for ".", 2 for "..", else 0.
export fn dot_count_range(data &Bytes, start, end UInt) UInt {
	n UInt := end - start
	if n == 0 or n > 2 { return 0 }

	for i in start..end {
		if data.get(i).to_int() != 46 { return 0 }
	}
	return n
}

export fn lower_ascii(data &Bytes) Bytes {
	var out = BytesBuilder()

	for i in 0..data.length() {
		c := data.get(i).to_int()
		out.append(ascii_lower(c).to_uint8_wrapping())
	}

	return out.build()
}

export fn valid_query(query &Bytes) Bool {
	for i in 0..query.length() {
		c := query.get(i).to_int()
		if c == 35 or c == 32 or c < 32 or c == 127 { return false }
		if (
			c == 37
			and (
				i + 2 >= query.length() or hex_value(query.get(i + 1).to_int()) < 0
				or hex_value(query.get(i + 2).to_int()) < 0
			)
		) {
			return false
		}
	}

	return true
}

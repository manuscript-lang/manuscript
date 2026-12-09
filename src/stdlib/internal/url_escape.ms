// Percent-escaping and byte-level URL rules, by the rules of Go's net/url.
//
// The escaping modes are ints: 0 path, 1 path segment, 2 host, 3 IPv6 zone, 4 user
// information, 5 query component, 6 fragment. Text is held as bytes because it may be
// invalid UTF-8 after unescaping.

import Bytes, BytesBuilder from "@std/bytes.ms"

export fn is_alnum(c Int) Bool {
	return (c >= 48 and c <= 57) or (c >= 65 and c <= 90) or (c >= 97 and c <= 122)
}

// The value of a hexadecimal digit, or -1.
export fn hex_value(c Int) Int {
	if c >= 48 and c <= 57 { return c - 48 }
	if c >= 65 and c <= 70 { return c - 55 }
	if c >= 97 and c <= 102 { return c - 87 }

	return -1
}

export fn hex_digit(value Int) UInt8 {
	if value < 10 { return (48 + value).to_uint8() or 0 }
	return (55 + value).to_uint8() or 0
}

// The punctuation each escaping mode leaves as it is, by mode. Letters, digits and
// `-._~` are never escaped; the query mode escapes everything else.
SAFE_PUNCTUATION := [
	"$&+=,/:;@", "$&+=:@", "!\"$&'()*+,:;<=>[]", "!\"$&'()*+,:;<=>[]", "$&+=,;", "",
	"!$&()*+,/:;=?@"
]

// Whether `byte` is one of the bytes of `set`.
fn in_set(set String, byte Int) Bool {
	return set.view_bytes().index_of_byte(byte.to_uint8() or 0, 0) != null
}

// Whether byte c is percent-escaped in mode m (0..6).
export fn should_escape(c, mode Int) Bool {
	if c >= 128 { return true }
	if is_alnum(c) or in_set("-._~", c) { return false }

	return not in_set(SAFE_PUNCTUATION[mode], c)
}

export fn escape(text Bytes, mode Int) Bytes {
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

		if c == 32 and mode == 5 {
			out.append(43)
		} else if should_escape(c, mode) {
			out.append(37)
			out.append(hex_digit(c / 16))
			out.append(hex_digit(c % 16))
		} else {
			out.append(c.to_uint8() or 0)
		}
	}

	return out.build()
}

// Whether the escape at `text[i..i + 3]`, already well formed, is allowed in `mode`.
fn escape_allowed(text Bytes, i UInt, mode Int) Bool {
	high := hex_value(text.get(i + 1).to_int())
	percent25 := text.get(i + 1).to_int() == 50 and text.get(i + 2).to_int() == 53
	if mode == 2 and high < 8 and not percent25 { return false }

	if mode == 3 {
		value := high * 16 + hex_value(text.get(i + 2).to_int())
		if not percent25 and value != 32 and should_escape(value, 2) { return false }
	}

	return true
}

// Whether the `%` at `text[i]` starts a complete escape that `mode` allows.
fn escape_valid(text Bytes, i UInt, mode Int) Bool {
	if i + 2 >= text.length() { return false }
	if hex_value(text.get(i + 1).to_int()) < 0 { return false }
	if hex_value(text.get(i + 2).to_int()) < 0 { return false }

	return escape_allowed(text, i, mode)
}

// How many bytes the text at `text[i]` takes when it is valid in `mode`: 3 for an
// escape, 1 for a byte, 0 when it is malformed or a host byte the mode forbids.
fn unit_width(text Bytes, i UInt, mode Int) UInt {
	c := text.get(i).to_int()
	if c == 37 { return if escape_valid(text, i, mode) { 3 } else { 0 } }

	host := mode == 2 or mode == 3
	return if host and c < 128 and should_escape(c, mode) { 0 } else { 1 }
}

// Whether `text` holds only valid escapes and bytes in `mode`.
fn units_valid(text Bytes, mode Int) Bool {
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
fn decode_units(text Bytes, mode Int) Bytes {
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
		} else if c == 43 and mode == 5 {
			byte = 32
		}

		out.append(byte.to_uint8() or 0)
		i += width
	}

	return out.build()
}

// Go's unescape: null for a malformed escape or a byte the mode forbids.
export fn unescape(text Bytes, mode Int) Bytes? {
	rewrite := (
		text.index_of_byte(37, 0) != null
		or (mode == 5 and text.index_of_byte(43, 0) != null)
	)

	// Nothing to validate or rewrite without `%`, a query `+` or a host byte to check.
	if not rewrite and mode != 2 and mode != 3 { return text.clone() }
	if not units_valid(text, mode) { return null }
	if not rewrite { return text.clone() }

	return decode_units(text, mode)
}

// The bytes `data[start..stop]`.
export fn sub(data Bytes, start, stop UInt) Bytes {
	if start > stop or stop > data.length() { return empty() }
	return data.view(start, stop).clone()
}

export fn empty() Bytes {
	return "".to_bytes()
}

export fn is_alpha(c Int) Bool {
	return (c >= 65 and c <= 90) or (c >= 97 and c <= 122)
}

// The index of the last `byte` in `data`, or null.
export fn last_index(data Bytes, byte Int) UInt? {
	var i = data.length()

	while i > 0 {
		i -= 1
		if data.get(i).to_int() == byte { return i }
	}

	return null
}

export fn starts_with(data Bytes, prefix String) Bool {
	return data.starts_with(prefix.view_bytes())
}

export fn has_control(data Bytes) Bool {
	for i in 0..data.length() {
		c := data.get(i).to_int()
		if c < 32 or c == 127 { return true }
	}

	return false
}

export fn userinfo_byte(c Int) Bool {
	return is_alnum(c) or in_set("!$%&'()*+,-.:;=@_~", c)
}

export fn valid_userinfo(data Bytes) Bool {
	for i in 0..data.length() {
		if not userinfo_byte(data.get(i).to_int()) { return false }
	}
	return true
}

// Whether `port` is empty or `:` and digits.
export fn valid_optional_port(port Bytes) Bool {
	if port.is_empty() { return true }
	if port.get(0).to_int() != 58 { return false }

	for i in 1..port.length() {
		c := port.get(i).to_int()
		if c < 48 or c > 57 { return false }
	}

	return true
}

export fn is_canonical(text Bytes, mode Int) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if c == 37 or should_escape(c, mode) { return false }
	}

	return true
}

export fn valid_encoded(text Bytes, mode Int) Bool {
	for i in 0..text.length() {
		c := text.get(i).to_int()
		if not in_set("!%:@[]$&'()*+,", c) and should_escape(c, mode) { return false }
	}

	return true
}

export fn count_byte(data Bytes, byte Int) UInt {
	var count UInt = 0
	for i in 0..data.length() {
		if data.get(i).to_int() == byte { count += 1 }
	}
	return count
}

export fn is_star(data Bytes) Bool {
	return data.length() == 1 and data.get(0).to_int() == 42
}

// 1 for ".", 2 for "..", else 0.
export fn dot_count_range(data Bytes, start, end UInt) UInt {
	n UInt := end - start
	if n == 0 or n > 2 { return 0 }

	for i in start..end {
		if data.get(i).to_int() != 46 { return 0 }
	}
	return n
}

export fn lower_ascii(data Bytes) Bytes {
	var out = BytesBuilder()

	for i in 0..data.length() {
		c := data.get(i).to_int()
		out.append((if c >= 65 and c <= 90 { c + 32 } else { c }).to_uint8() or 0)
	}

	return out.build()
}

export fn valid_query(query Bytes) Bool {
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

// The width of the UTF-8 sequence a lead byte starts, or 0.
export fn sequence_width(lead Int) UInt {
	if lead >= 194 and lead <= 223 { return 2 }
	if lead >= 224 and lead <= 239 { return 3 }
	if lead >= 240 and lead <= 244 { return 4 }

	return 0
}

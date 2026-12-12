// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	bytes_ptr, pointer_to from "@std/c.ms",

	ms_html_entities_at from "@std/internal/abi/data.ms",
	memcmp, memcpy from "@std/internal/c/memory.ms",
	ascii_alnum, hex_value from "@std/internal/text/ascii.ms",
	first_html_special from "@std/internal/text/scan.ms",
	append_utf8 from "@std/internal/text/utf8.ms",
)

// Character-reference decoding and text escaping for `@std/data/html.ms`.
// The 2,231 sorted HTML5 entity entries live in `src/runtime/std/html_entities.bin`
// (embedded as `ms_html_entities`):
//   [0..17848):     2231 little-endian u64 keys (first 8 bytes of name, `.`-padded, BE order)
//   [17848..44620): 2231 12-byte rows (code1: u32, code2: u32, tail_off: u16, tail_len: u8, pad: u8)
//   [44620..end):   packed name bytes past the 8th byte

ENTITY_NAME_WIDTH UInt := 32
NAME_KEY_BYTES UInt := 8
ENTITY_META_OFF UInt := 17848
ENTITY_TAIL_OFF UInt := 44620
// Table rows of the names starting with each of A to Z then a to z: letter k owns rows
// ENTITY_BOUNDS[k] to ENTITY_BOUNDS[k + 1].
ENTITY_BOUNDS List[UInt] := [
	0, 27, 39, 75, 129, 159, 167, 189, 201, 230, 237, 245, 305, 314, 386, 415, 434, 439,
	484, 524, 547, 587, 604, 609, 613, 624, 634, 703, 819, 918, 984, 1051, 1090, 1150,
	1178, 1234, 1242, 1252, 1406, 1446, 1614, 1675, 1744, 1755, 1859, 2017, 2075, 2127,
	2169, 2180, 2204, 2218, 2231
]
// Windows-1252 replacements for numeric references 0x80 to 0x9F (HTML5 spec table).
CP1252 List[Int] := [
	0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030,
	0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C,
	0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D,
	0x017E, 0x0178
]
// All entity names that do not end with `;` are at most this long.
LONGEST_WITHOUT_SEMICOLON UInt := 6
NO_ROW UInt := 18446744073709551615
NO_DIGIT UInt := 18446744073709551615
SATURATED := 0x110000

fn blob_i64(off UInt) Int {
	var v Int = 0
	void memcpy(pointer_to(v), ms_html_entities_at(off), 8)
	return v
}

fn blob_u32(off UInt) Int {
	var v UInt32 = 0
	void memcpy(pointer_to(v), ms_html_entities_at(off), 4)
	return v.to_int()
}

fn blob_u16(off UInt) UInt {
	var v UInt16 = 0
	void memcpy(pointer_to(v), ms_html_entities_at(off), 2)
	return v.to_uint64()
}

fn blob_u8(off UInt) UInt {
	var v UInt8 = 0
	void memcpy(pointer_to(v), ms_html_entities_at(off), 1)
	return v.to_uint64()
}

fn append_scalar(var out &BytesBuilder, rune Int) Void {
	valid := rune <= 0x10FFFF and not (rune >= 0xD800 and rune <= 0xDFFF)
	append_utf8(out, if valid { rune } else { 0xFFFD })
}

// The value of `c` as a digit in `radix`, or `NO_DIGIT`.
fn digit_value(c Int, radix UInt) UInt {
	value := hex_value(c).to_uint64() or 99
	if value < radix { return value }

	return NO_DIGIT
}

// The first 8 bytes of `data[at..stop]`, padded with `.` (which sorts before every name
// byte), as a big-endian integer, so names order as integers.
fn name_key(data &Bytes, at, stop UInt) Int {
	var key = 0

	for j in 0..NAME_KEY_BYTES {
		c := if at + j < stop { data.get(at + j).to_int() } else { 46 }
		key = key * 256 + c
	}

	return key
}

// Orders the bytes of `data[at..at + size]` after the 8th against table row `row`,
// whose first 8 bytes equal the name's key.
fn compare_tail(row UInt, data &Bytes, at, size UInt) Int {
	meta := ENTITY_META_OFF + row * 12
	tail_off := ENTITY_TAIL_OFF + blob_u16(meta + 8)
	tail_len := blob_u8(meta + 10)
	want_len := if size > NAME_KEY_BYTES { size - NAME_KEY_BYTES } else { 0 }
	n := want_len.min(tail_len)

	if n > 0 {
		want := data.view(at + NAME_KEY_BYTES, at + NAME_KEY_BYTES + n)
		cmp := memcmp(bytes_ptr(want), ms_html_entities_at(tail_off), n).to_int()
		if cmp != 0 { return cmp }
	}

	return if want_len < tail_len { -1 } else if want_len > tail_len { 1 } else { 0 }
}

// How the 8-byte `key` of a name orders against that of table row `row`: -1, 1, or 0
// when they are equal and the rest of the name decides.
fn key_order(row UInt, key Int) Int {
	row_key := blob_i64(row * 8)
	if key < row_key { return -1 }

	return if key > row_key { 1 } else { 0 }
}

// The index of the A-Z then a-z range a name starting with `lead` falls in, or
// `NO_ROW`.
fn letter_index(lead Int) UInt {
	if lead >= 97 and lead <= 122 { return (lead - 71).to_uint64() or NO_ROW }
	if lead >= 65 and lead <= 90 { return (lead - 65).to_uint64() or NO_ROW }

	return NO_ROW
}

// The table row of the entity called `data[at..stop]`, or `NO_ROW`.
fn find_entity(data &Bytes, at, stop UInt) UInt {
	size := stop - at
	if size > ENTITY_NAME_WIDTH or size == 0 { return NO_ROW }

	letter := letter_index(data.get(at).to_int())
	if letter == NO_ROW { return NO_ROW }

	key := name_key(data, at, stop)
	var low = ENTITY_BOUNDS[letter]
	var high = ENTITY_BOUNDS[letter + 1]

	while low < high {
		middle := low + (high - low) / 2
		first := key_order(middle, key)
		order := if first != 0 { first } else { compare_tail(middle, data, at, size) }
		if order == 0 { return middle }

		if order < 0 { high = middle } else { low = middle + 1 }
	}

	return NO_ROW
}

// The code point of table row `row`: the first, or the second when `second` is set (0
// when absent).
fn entity_code(row UInt, second Bool) Int {
	var off = ENTITY_META_OFF + row * 12
	if second { off += 4 }
	return blob_u32(off)
}

fn append_entity(var out &BytesBuilder, row UInt) Void {
	append_scalar(out, entity_code(row, false))

	second := entity_code(row, true)
	if second != 0 { append_scalar(out, second) }
}

// A run of digits and the offset after it.
type NumberRun {
	value Int
	end UInt
}

// Reads the digits of `radix` from `start`. The value saturates above U+10FFFF so a
// long run of digits maps to U+FFFD.
fn scan_number(data &Bytes, start, radix UInt) NumberRun {
	var i = start
	var x = 0

	while i < data.length() {
		digit := digit_value(data.get(i).to_int(), radix)
		if digit == NO_DIGIT { break }

		x = x * (radix.to_int() or 0) + (digit.to_int() or 0)
		if x > SATURATED { x = SATURATED }
		i += 1
	}

	return NumberRun(value: x, end: i)
}

// The scalar a numeric reference to `x` stands for: Windows-1252 for 0x80 to 0x9F,
// U+FFFD for zero, a surrogate or an out-of-range value.
fn numeric_rune(x Int) Int {
	if x >= 0x80 and x <= 0x9F { return CP1252[x - 0x80] }
	if x == 0 or (x >= 0xD800 and x <= 0xDFFF) or x > 0x10FFFF { return 0xFFFD }

	return x
}

// A numeric reference at `data[at]` (`&#`): appends its code point and returns the
// bytes consumed, or 0 for a reference without digits (the `&` stays literal).
fn numeric_reference(data &Bytes, at UInt, var out &BytesBuilder) UInt {
	hex_at := at + 2
	hex := (
		hex_at < data.length()
		and (data.get(hex_at).to_int() == 120 or data.get(hex_at).to_int() == 88)
	)
	var digits_start = hex_at
	var radix UInt = 10

	if hex {
		digits_start += 1
		radix = 16
	}

	run := scan_number(data, digits_start, radix)
	terminated := run.end < data.length() and data.get(run.end).to_int() == 59

	// The tokenizer decodes a digitless `&#x;` as U+FFFD; the string form keeps it
	// literal.
	if run.end == digits_start and not (hex and terminated) { return 0 }

	append_scalar(out, numeric_rune(run.value))

	var end = run.end
	if terminated { end += 1 }
	return end - at
}

// The longest prefix of `name` without `;` that is an entity, for text outside
// attributes: appends it and returns the bytes it consumed after the `&`, plus one, or
// 0.
fn legacy_prefix(data &Bytes, at, stop UInt, var out &BytesBuilder) UInt {
	var j = stop - at - 1
	if j > LONGEST_WITHOUT_SEMICOLON { j = LONGEST_WITHOUT_SEMICOLON }

	while j >= 2 {
		row := find_entity(data, at, at + j)

		if row != NO_ROW {
			append_scalar(out, entity_code(row, false))
			return j + 1
		}

		j -= 1
	}

	return 0
}

// The end of the name after `&` at `from`: past its letters and digits and a closing
// `;`.
fn name_end(data &Bytes, from UInt) UInt {
	var i = from

	while i < data.length() {
		c := data.get(i).to_int()
		i += 1
		if ascii_alnum(c) { continue }

		if c != 59 { i -= 1 }
		break
	}

	return i
}

// A numeric reference at `data[at]`, or a literal `&` when it has no digits; returns
// the bytes consumed.
fn numeric_or_literal(data &Bytes, at UInt, var out &BytesBuilder) UInt {
	used := numeric_reference(data, at, out)
	if used != 0 { return used }

	out.append(38)
	return 1
}

// The entity named in `data[at + 1..end]`: appends it and returns the bytes consumed,
// or 0 when the text is not one. In an attribute, a name without `;` before `=` stays
// literal.
fn named_reference(
	data &Bytes, at, end UInt, var out &BytesBuilder, attribute Bool
) UInt {
	length := end - at - 1
	if length == 0 { return 0 }

	semicolon := data.get(end - 1).to_int() == 59
	followed_by_equals := end < data.length() and data.get(end).to_int() == 61
	if attribute and not semicolon and followed_by_equals { return 0 }

	row := find_entity(data, at + 1, end)

	if row != NO_ROW {
		append_entity(out, row)
		return end - at
	}

	return if attribute { 0 } else { legacy_prefix(data, at + 1, end, out) }
}

// A reference at `data[at]` (`&`): appends its replacement, or the bytes unchanged, and
// returns the bytes consumed.
fn reference(data &Bytes, at UInt, var out &BytesBuilder, attribute Bool) UInt {
	if at + 1 >= data.length() {
		out.append(38)
		return 1
	}

	if data.get(at + 1).to_int() == 35 { return numeric_or_literal(data, at, out) }

	end := name_end(data, at + 1)
	used := named_reference(data, at, end, out, attribute)
	if used != 0 { return used }

	out.append_bytes(data.view(at, end))
	return end - at
}

// True when `data[i..]` is `&#x;` or `&#X;`.
fn is_empty_hex(data &Bytes, i UInt) Bool {
	if data.length() - i < 4 or data.get(i + 1).to_int() != 35 { return false }
	if data.get(i + 3).to_int() != 59 { return false }

	return data.get(i + 2).to_int() == 120 or data.get(i + 2).to_int() == 88
}

// `text` with its character references decoded. `literal_empty_hex` keeps `&#x;` literal (the string form).
export fn decode_references(text &String, attribute, literal_empty_hex Bool) String {
	data := text.view_bytes()
	size := data.length()
	first := data.index_of_byte(38, 0)
	if first == null { return text.clone() }

	var out = BytesBuilder()
	var i UInt = 0

	while i < size {
		amp := data.index_of_byte(38, i) or size
		out.append_bytes(data.view(i, amp))
		i = amp
		if i == size { break }

		if literal_empty_hex and is_empty_hex(data, i) {
			out.append_bytes(data.view(i, i + 4))
			i += 4
		} else {
			i += reference(data, i, out, attribute)
		}
	}

	return out.build().decode_utf8() or ""
}

// The replacement for one of the five bytes escaped in an HTML text or quoted attribute
// context, else "".
fn replacement(c Int) String {
	if c == 38 { return "&amp;" }
	if c == 39 { return "&#39;" }
	if c == 60 { return "&lt;" }
	if c == 62 { return "&gt;" }
	if c == 34 { return "&#34;" }

	return ""
}

// `text` safe for an HTML text or quoted attribute context.
export fn escape_text(text &String) String {
	data := text.view_bytes()
	size := data.length()
	var out = BytesBuilder()
	var start UInt = 0
	var at = first_html_special(data, size, 0)

	while at < size {
		out.append_bytes(data.view(start, at))
		out.append_bytes(replacement(data.get(at).to_int()).view_bytes())
		start = at + 1
		at = first_html_special(data, size, start)
	}

	if start == 0 { return text.clone() }

	out.append_bytes(data.view(start, data.length()))
	return out.build().decode_utf8() or ""
}

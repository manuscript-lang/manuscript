// Writing of tar archives in the ustar format, with PAX headers for long or non-ASCII
// names.

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	BLOCK,
	MAX_USTAR_SIZE,
	NAME_FIELD,
	PREFIX_FIELD,
	TAR_TYPE_DIR,
	TAR_TYPE_REG,
	TYPE_X_HEADER,
	is_ascii,
	padding from "@std/internal/archive/tar.ms",
)

CHECKSUM_START UInt := 148
CHECKSUM_END UInt := 156

fn make_zero_block() BytesBuilder {
	var blk = BytesBuilder()
	blk.reserve(BLOCK)
	for ignored in 0..BLOCK {
		blk.append(0)
	}
	return blk
}

fn put_string(var blk &BytesBuilder, offset, field_length UInt, s &Bytes) Void {
	slen := s.length()
	n := if slen < field_length { slen } else { field_length }
	for i in 0..n {
		blk.set(offset + i, s.get(i))
	}
	if slen < field_length {
		blk.set(offset + slen, 0)
	}

	if slen > field_length and blk.get(offset + field_length - 1).to_int() == 47 {
		var end = field_length - 1
		while end > 0 and s.get(end - 1).to_int() == 47 {
			end -= 1
		}
		blk.set(offset + end, 0)
	}
}

fn put_octal(var blk &BytesBuilder, offset, field_length, val UInt) Void {
	var digits List[UInt8] = []
	var x = val

	while true {
		digits.append((48 + (x % 8)).to_uint8() or 48)
		x /= 8
		if x == 0 { break }
	}

	width := field_length - 1
	var text = BytesBuilder()
	text.reserve(field_length)
	for ignored in digits.length()..width {
		text.append(48)
	}

	var k = digits.length()

	while k > 0 {
		k -= 1
		text.append(digits[k])
	}

	put_string(blk, offset, field_length, text.build())
}

fn finish_block(var blk &BytesBuilder) Void {
	for i in CHECKSUM_START..CHECKSUM_END {
		blk.set(i, 32)
	}

	var unsigned_sum UInt = 0
	for i in 0..BLOCK {
		unsigned_sum += blk.get(i).to_uint64()
	}
	put_octal(blk, 148, 7, unsigned_sum)
	blk.set(155, 32)
}

type SplitUstar {
	prefix, suffix Bytes
}

// The index of the slash where `name` splits into a ustar prefix and name, or null. The
// prefix may hold 155 bytes, so the split is the last slash within the first 156.
fn ustar_slash(name &Bytes) UInt? {
	var length UInt = name.length()

	if length > 156 {
		length = 156
	} else if name.get(length - 1).to_int() == 47 {
		length -= 1
	}

	var i UInt = length
	while i > 0 and name.get(i - 1).to_int() != 47 { i -= 1 }

	// No slash, or one at index 0, leaves no prefix.
	if i < 2 { return null }

	return i - 1
}

fn split_ustar(name &Bytes) SplitUstar? {
	if name.length() <= NAME_FIELD or not is_ascii(name) { return null }

	slash := ustar_slash(name)
	if slash == null { return null }

	i := slash
	suffix_length := name.length() - i - 1
	if suffix_length > NAME_FIELD or suffix_length == 0 or i > PREFIX_FIELD {
		return null
	}

	return SplitUstar(
		prefix: name.view(0, i).clone(), suffix: name.view(i + 1, name.length()).clone()
	)
}

fn append_uint_decimal(var out &BytesBuilder, value UInt) Void {
	text := f"{value}".to_bytes()
	out.append_bytes(text)
}

fn append_pax_record(var out &BytesBuilder, key, value &Bytes) Void {
	base := key.length() + value.length() + 3
	base_digits := f"{base}".to_bytes().length()
	var size = base + base_digits
	var rec = BytesBuilder()

	for ignored in 0..2 {
		rec.clear()
		append_uint_decimal(rec, size)
		rec.append(32)
		rec.append_bytes(key)
		rec.append(61)
		rec.append_bytes(value)
		rec.append(10)
		if rec.length() == size { break }

		size = rec.length()
	}

	out.append_bytes(rec.build())
}

// Whether `seg` is `count` dots: `.` or `..`.
fn is_dots(seg &Bytes, count UInt) Bool {
	if seg.length() != count { return false }

	for i in 0..count {
		if seg.get(i).to_int() != 46 { return false }
	}
	return true
}

// Adds a path segment to `stack`: empty and `.` segments vanish, and `..` removes the
// one before it unless that is a `..` itself.
fn push_segment(var stack &List[Bytes], seg &Bytes) Void {
	if seg.is_empty() or is_dots(seg, 1) { return }

	if (
		is_dots(seg, 2) and not stack.is_empty()
		and not is_dots(stack[stack.length() - 1], 2)
	) {
		void stack.pop()
		return
	}

	stack.append(seg.clone())
}

// Adds the segments of the slash-separated `part` to `stack`.
fn push_segments(var stack &List[Bytes], part &Bytes) Void {
	var start UInt = 0

	for i in 0..(part.length() + 1) {
		if i < part.length() and part.get(i).to_int() != 47 { continue }

		push_segment(stack, part.view(start, i).clone())
		start = i + 1
	}
}

fn pax_header_name(name &Bytes) Bytes {
	var slash = name.length()
	var k = name.length()

	while k > 0 {
		if name.get(k - 1).to_int() == 47 {
			slash = k - 1
			break
		}

		k -= 1
	}

	dir := if slash < name.length() {
		name.view(0, slash + 1).clone()
	} else {
		Bytes([])
	}
	file := if slash < name.length() {
		name.view(slash + 1, name.length()).clone()
	} else {
		name.clone()
	}
	var stack List[Bytes] = []
	for part in [dir, "PaxHeaders.0".to_bytes(), file] { push_segments(stack, part) }

	var out = BytesBuilder()

	for i in 0..stack.length() {
		if i > 0 { out.append(47) }
		out.append_bytes(stack[i])
	}

	return out.build()
}

fn append_ascii(s &Bytes, limit UInt) Bytes {
	var out = BytesBuilder()
	var kept UInt = 0

	for i in 0..s.length() {
		if kept >= limit { break }

		b := s.get(i).to_int()

		if b < 128 and b != 0 {
			out.append(s.get(i))
			kept += 1
		}
	}

	return out.build()
}

fn pad_block(var out &BytesBuilder) Void {
	for ignored in 0..padding(out.length()) {
		out.append(0)
	}
}

fn common_fields(var blk &BytesBuilder, mode, size UInt, flag Int, devices Bool) Void {
	put_octal(blk, 100, 8, mode)
	put_octal(blk, 108, 8, 0)
	put_octal(blk, 116, 8, 0)
	put_octal(blk, 124, 12, size)
	put_octal(blk, 136, 12, 0)
	blk.set(156, flag.to_uint8() or 0)

	if devices {
		put_octal(blk, 329, 8, 0)
		put_octal(blk, 337, 8, 0)
	}

	blk.set(257, 117)
	blk.set(258, 115)
	blk.set(259, 116)
	blk.set(260, 97)
	blk.set(261, 114)
	blk.set(262, 0)
	blk.set(263, 48)
	blk.set(264, 48)
	finish_block(blk)
}

fn raw_pax(var out &BytesBuilder, name, data &Bytes) Void {
	var blk = make_zero_block()
	put_string(blk, 0, NAME_FIELD, name)
	common_fields(blk, 0, data.length(), TYPE_X_HEADER, false)
	out.append_bytes(blk.build())
	out.append_bytes(data)
	pad_block(out)
}

// Names the entry in `blk`: as ustar prefix and name when they fit, else as a name with
// a PAX header (written to `out` first) that holds the full path.
fn put_name(var out, blk &BytesBuilder, name &Bytes) Void {
	split := split_ustar(name)

	if split != null {
		put_string(blk, 0, NAME_FIELD, split.suffix)
		put_string(blk, 345, PREFIX_FIELD, split.prefix)
		return
	}

	if name.length() <= NAME_FIELD and is_ascii(name) {
		put_string(blk, 0, NAME_FIELD, name)
		return
	}

	var record = BytesBuilder()
	append_pax_record(record, "path".to_bytes(), name)
	raw_pax(out, pax_member_name(name), record.build())
	put_string(blk, 0, NAME_FIELD, append_ascii(name, name.length()))
}

// The name of the PAX header member for `name`, without trailing slashes.
fn pax_member_name(name &Bytes) Bytes {
	var pax_name = append_ascii(pax_header_name(name), NAME_FIELD)
	while not pax_name.is_empty() and pax_name.get(
		pax_name.length() - 1
	).to_int() == 47 {
		pax_name = pax_name.view(0, pax_name.length() - 1).clone()
	}
	return pax_name
}

export fn tar_write_entry(
	var out &BytesBuilder, name, data &Bytes, directory Bool
) Bool {
	var size UInt = 0
	if not directory { size = data.length() }
	if size >= MAX_USTAR_SIZE { return false }

	var blk = make_zero_block()
	put_name(out, blk, name)

	var mode UInt = 384
	if directory { mode = 448 }

	flag := if directory { TAR_TYPE_DIR } else { TAR_TYPE_REG }
	common_fields(blk, mode, size, flag, true)
	out.append_bytes(blk.build())
	if not directory { out.append_bytes(data) }
	pad_block(out)
	return true
}

export fn tar_finish(var out &BytesBuilder) Void {
	for ignored in 0..(2 * BLOCK) {
		out.append(0)
	}
}

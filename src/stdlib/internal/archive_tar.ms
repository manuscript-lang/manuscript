import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	invalid_data from "@std/internal/errors.ms",
)

BLOCK UInt := 512
CHECKSUM_START UInt := 148
CHECKSUM_END UInt := 156
NAME_FIELD UInt := 100
PREFIX_FIELD UInt := 155
MAX_SPECIAL UInt := 1048576
MAX_USTAR_SIZE UInt := 8589934592
I64_MAX UInt := 9223372036854775807
export TAR_TYPE_REG_A := 0
export TAR_TYPE_REG := 48
TAR_TYPE_LINK := 49
TAR_TYPE_SYMLINK := 50
TAR_TYPE_CHAR := 51
TAR_TYPE_BLK := 52
export TAR_TYPE_DIR := 53
TAR_TYPE_FIFO := 54
TYPE_GNU_LONG_LINK := 75
TYPE_GNU_LONG_NAME := 76
TYPE_GNU_SPARSE := 83
export TAR_TYPE_X_GLOBAL := 103
TYPE_X_HEADER := 120
FORMAT_UNKNOWN := 0
FORMAT_V7 := 1
FORMAT_USTAR_PAX := 2
FORMAT_STAR := 3
FORMAT_GNU := 4
// A position or id that is absent.
NO_POS UInt := 18446744073709551615

export type TarItem {
	name Bytes
	typeflag Int
	start, length, size UInt
	truncated Bool
}

export type TarReader {
	pos, pad UInt
}

export fn tar_reader_new() TarReader {
	return TarReader(pos: 0, pad: 0)
}

type PaxRecord {
	key, value Bytes
}

fn u64_max() UInt64 {
	return 18446744073709551615
}

fn i64_max_u64() UInt64 {
	return 9223372036854775807
}

fn u64_to_i64_wrapping(x UInt64) Int {
	if x <= i64_max_u64() { return x.to_int() or 0 }

	inv := u64_max() - x
	return -(inv.to_int() or 0) - 1
}

fn is_header_only(typeflag Int) Bool {
	return typeflag >= 49 and typeflag <= 54
}

fn padding(size UInt) UInt {
	rem := size % BLOCK
	if rem == 0 { return 0 }

	return BLOCK - rem
}

fn is_zero_block(data Bytes, start UInt) Bool {
	for i in 0..BLOCK {
		if data.get(start + i).to_int() != 0 { return false }
	}
	return true
}

fn parse_c_string(data Bytes, start, width UInt) Bytes {
	var end UInt = start
	limit := start + width
	while end < limit and data.get(end).to_int() != 0 {
		end += 1
	}
	return data.view(start, end).clone()
}

fn bytes_eq(a, b Bytes) Bool {
	if a.length() != b.length() { return false }

	for i in 0..a.length() {
		if a.get(i) != b.get(i) { return false }
	}
	return true
}

fn bytes_has_byte(s Bytes, byte_val Int) Bool {
	for i in 0..s.length() {
		if s.get(i).to_int() == byte_val { return true }
	}
	return false
}

fn bytes_starts_with(s, prefix Bytes) Bool {
	if s.length() < prefix.length() { return false }

	for i in 0..prefix.length() {
		if s.get(i) != prefix.get(i) { return false }
	}
	return true
}

fn spans_ascii_eq(data Bytes, start UInt, expected Bytes) Bool {
	if start + expected.length() > data.length() { return false }

	for i in 0..expected.length() {
		if data.get(start + i) != expected.get(i) { return false }
	}
	return true
}

fn is_ascii(s Bytes) Bool {
	for i in 0..s.length() {
		b := s.get(i).to_int()
		if b >= 128 or b == 0 { return false }
	}

	return true
}

fn is_pad_byte(c Int) Bool {
	return c == 32 or c == 0
}

fn parse_octal(data Bytes, start_pos, width UInt) Int! {
	var start UInt = start_pos
	var end = start_pos + width
	while start < end and is_pad_byte(data.get(start).to_int()) {
		start += 1
	}
	while end > start and is_pad_byte(data.get(end - 1).to_int()) {
		end -= 1
	}
	if start == end { return ok(0) }

	s := parse_c_string(data, start, end - start)
	if s.is_empty() { return error(invalid_data()) }

	limit := (u64_max() - (7.to_uint64() or 0)) / (8.to_uint64() or 1)
	eight := 8.to_uint64() or 1
	var x = 0.to_uint64() or 0

	for i in 0..s.length() {
		ch := s.get(i).to_int()
		if ch < 48 or ch > 55 or x > limit { return error(invalid_data()) }

		x = x * eight + ((ch - 48).to_uint64() or 0)
	}

	return ok(u64_to_i64_wrapping(x))
}

fn parse_numeric(data Bytes, start, width UInt) Int! {
	if width <= 0 { return ok(0) }

	lead := data.get(start).to_int()
	if (lead & 128) == 0 { return parse_octal(data, start, width) }

	inverse := if (lead & 64) != 0 { 255 } else { 0 }
	top_limit := 72057594037927935.to_uint64() or 0
	mult256 := 256.to_uint64() or 1
	var x = 0.to_uint64() or 0

	for i in 0..width {
		var c = data.get(start + i).to_int() ^ inverse
		if i == 0 { c = (c & 127) }
		if x > top_limit { return error(invalid_data()) }

		x = x * mult256 + (c.to_uint64() or 0)
	}

	if x > i64_max_u64() { return error(invalid_data()) }
	if inverse == 255 { return ok(-(x.to_int() or 0) - 1) }

	return ok(x.to_int() or 0)
}

fn checksums_match(data Bytes, start UInt, expected Int) Bool {
	var unsigned_sum = 0
	var signed_sum = 0

	for i in 0..BLOCK {
		c := if i >= 148 and i < 156 {
			32
		} else {
			data.get(start + i).to_int()
		}
		unsigned_sum += c
		signed_sum += if c >= 128 { c - 256 } else { c }
	}

	return expected == unsigned_sum or expected == signed_sum
}

fn block_format(data Bytes, start UInt) Int {
	chk_res := parse_octal(data, start + 148, 8)
	if chk_res.is_error() { return FORMAT_UNKNOWN }

	chk := chk_res.get_or(0)
	if not checksums_match(data, start, chk) { return FORMAT_UNKNOWN }

	ustar_pax := Bytes([117, 115, 116, 97, 114, 0])
	star_trail := Bytes([116, 97, 114, 0])
	ustar_gnu := Bytes([117, 115, 116, 97, 114, 32])
	ver_gnu := Bytes([32, 0])
	ustar := spans_ascii_eq(data, start + 257, ustar_pax)
	if ustar and spans_ascii_eq(data, start + 508, star_trail) { return FORMAT_STAR }
	if ustar { return FORMAT_USTAR_PAX }
	if (
		spans_ascii_eq(data, start + 257, ustar_gnu)
		and spans_ascii_eq(data, start + 263, ver_gnu)
	) {
		return FORMAT_GNU
	}

	return FORMAT_V7
}

fn validate_fields(data Bytes, start UInt, format Int) UInt! {
	size := parse_numeric(data, start + 124, 12)?
	void parse_numeric(data, start + 100, 8)?
	void parse_numeric(data, start + 108, 8)?
	void parse_numeric(data, start + 116, 8)?
	void parse_numeric(data, start + 136, 12)?
	if size.to_uint64() == null { return error(invalid_data()) }
	if format == FORMAT_V7 { return ok(size.to_uint64() or 0) }

	void parse_numeric(data, start + 329, 8)?
	void parse_numeric(data, start + 337, 8)?

	if format == FORMAT_STAR {
		void parse_numeric(data, start + 476, 12)?
		void parse_numeric(data, start + 488, 12)?
	}

	return ok(size.to_uint64() or 0)
}

fn times_ok(data Bytes, start, width UInt) Bool {
	if data.get(start).to_int() == 0 { return true }
	return parse_numeric(data, start, width).is_ok()
}

fn header_prefix(data Bytes, start UInt, format Int) Bytes {
	if format == FORMAT_USTAR_PAX {
		return parse_c_string(data, start + 345, PREFIX_FIELD)
	}
	if format == FORMAT_STAR { return parse_c_string(data, start + 345, 131) }

	if (
		format == FORMAT_GNU
		and not (times_ok(data, start + 345, 12) and times_ok(data, start + 357, 12))
	) {
		p := parse_c_string(data, start + 345, PREFIX_FIELD)
		if is_ascii(p) { return p }
	}

	return Bytes([])
}

fn parse_dec(s Bytes) Int! {
	var i UInt = 0
	var negative = false

	if not s.is_empty() {
		first := s.get(0).to_int()

		if first == 43 or first == 45 {
			negative = first == 45
			i = 1
		}
	}

	if i >= s.length() { return error(invalid_data()) }

	ten := 10.to_uint64() or 1
	limit := (u64_max() - (9.to_uint64() or 0)) / ten
	var x = 0.to_uint64() or 0

	while i < s.length() {
		ch := s.get(i).to_int()
		if ch < 48 or ch > 57 or x > limit { return error(invalid_data()) }

		x = x * ten + ((ch - 48).to_uint64() or 0)
		i += 1
	}

	max_mag := if negative { i64_max_u64() + (1.to_uint64() or 0) } else { i64_max_u64() }
	if x > max_mag { return error(invalid_data()) }

	if negative {
		if x == max_mag { return ok(-9223372036854775807 - 1) }
		return ok(-(x.to_int() or 0))
	}

	return ok(x.to_int() or 0)
}

fn pax_valid_record(key, value Bytes) Bool {
	if key.is_empty() or bytes_has_byte(key, 61) { return false }

	value_key := (
		bytes_eq(key, "path".to_bytes()) or bytes_eq(key, "linkpath".to_bytes())
		or bytes_eq(key, "uname".to_bytes()) or bytes_eq(key, "gname".to_bytes())
	)
	if value_key { return not bytes_has_byte(value, 0) }

	return not bytes_has_byte(key, 0)
}

fn parse_pax(s Bytes) List[PaxRecord]! {
	var out List[PaxRecord] = []
	var at UInt = 0
	total_len := s.length()
	var sparse_seen = 0

	while at < total_len {
		var space = at
		while space < total_len and s.get(space).to_int() != 32 {
			space += 1
		}
		if space >= total_len { return error(invalid_data()) }

		n_res := parse_dec(s.view(at, space).clone())
		if n_res.is_error() { return error(invalid_data()) }

		n := n_res.get_or(0).to_uint64() or 0
		space_rel := space - at
		rem := total_len - at
		if n < 5 or n > rem or n < space_rel + 1 { return error(invalid_data()) }

		body_len := n - (space_rel + 1)
		if body_len == 0 or space_rel + 1 + body_len > rem {
			return error(invalid_data())
		}
		if s.get(space + body_len).to_int() != 10 { return error(invalid_data()) }

		rec_start := space + 1
		rec_end := space + body_len
		var eq = rec_start
		while eq < rec_end and s.get(eq).to_int() != 61 {
			eq += 1
		}
		if eq >= rec_end { return error(invalid_data()) }

		key := s.view(rec_start, eq).clone()
		value := s.view(eq + 1, rec_end).clone()
		if not pax_valid_record(key, value) { return error(invalid_data()) }

		at += n

		is_off := bytes_eq(key, "GNU.sparse.offset".to_bytes())
		is_num := bytes_eq(key, "GNU.sparse.numbytes".to_bytes())

		if not is_off and not is_num {
			out.append(PaxRecord(key: key, value: value))
		} else {
			want_offset := sparse_seen % 2 == 0
			if (
				(want_offset and not is_off) or (not want_offset and not is_num)
				or bytes_has_byte(value, 44)
			) {
				return error(invalid_data())
			}

			sparse_seen += 1
			out.append(PaxRecord(key: "GNU.sparse.map".to_bytes(), value: Bytes([])))
		}
	}

	return ok(out)
}

fn parse_pax_time(s Bytes) Bool {
	var dot = s.length()

	for i in 0..s.length() {
		if s.get(i).to_int() == 46 {
			dot = i
			break
		}
	}

	if parse_dec(s.view(0, dot).clone()).is_error() { return false }

	for i in (dot + 1)..s.length() {
		ch := s.get(i).to_int()
		if ch < 48 or ch > 57 { return false }
	}

	return true
}

fn merge_record(var item TarItem, record PaxRecord) Bool {
	key := record.key
	val := record.value
	if val.is_empty() { return true }

	if bytes_eq(key, "path".to_bytes()) {
		item.name = val.clone()
		return true
	}

	if bytes_eq(key, "uid".to_bytes()) or bytes_eq(key, "gid".to_bytes()) {
		return parse_dec(val).is_ok()
	}
	if (
		bytes_eq(key, "atime".to_bytes()) or bytes_eq(key, "mtime".to_bytes())
		or bytes_eq(key, "ctime".to_bytes())
	) {
		return parse_pax_time(val)
	}

	if bytes_eq(key, "size".to_bytes()) {
		parsed := parse_dec(val)
		if parsed.is_error() { return false }

		size := parsed.get_or(0).to_uint64()
		if size == null { return false }

		item.size = size
		return true
	}

	return true
}

fn merge_pax(var item TarItem, records List[PaxRecord]) Bool {
	var sparse = false
	sparse_prefix := "GNU.sparse.".to_bytes()

	for rec in records {
		if not merge_record(item, rec) { return false }

		if bytes_starts_with(rec.key, sparse_prefix) { sparse = true }
	}

	if sparse { item.typeflag = TYPE_GNU_SPARSE }
	return true
}

fn take_bytes(data Bytes, var r TarReader, n UInt) UInt? {
	if n == NO_POS or n > data.length() - r.pos { return null }

	start := r.pos
	r.pos += n
	return start
}

fn place_data(data Bytes, var r TarReader, var item TarItem, body_size UInt) Void {
	available := if r.pos < data.length() { data.length() - r.pos } else { 0 }
	item.start = r.pos
	item.truncated = body_size > available
	item.length = if item.truncated { available } else { body_size }
	r.pos += item.length
}

fn empty_tar_item() TarItem {
	return TarItem(
		name: Bytes([]), typeflag: 0, start: 0, length: 0, size: 0, truncated: false
	)
}

export fn tar_next(data Bytes, var r TarReader) TarItem?! {
	var item = empty_tar_item()
	var pax List[PaxRecord] = []
	var have_pax = false
	var long_name = Bytes([])
	var has_long_name = false

	while true {
		if take_bytes(data, r, r.pad) == null { return ok(null) }

		r.pad = 0
		if r.pos >= data.length() { return ok(null) }

		hdr_start := take_bytes(data, r, BLOCK)
		if hdr_start == null { return error(invalid_data()) }

		if is_zero_block(data, hdr_start) {
			if r.pos >= data.length() { return ok(null) }

			second := take_bytes(data, r, BLOCK)
			if second == null or not is_zero_block(data, second) {
				return error(invalid_data())
			}

			return ok(null)
		}

		format := block_format(data, hdr_start)
		if format == FORMAT_UNKNOWN { return error(invalid_data()) }

		hdr_size := validate_fields(data, hdr_start, format)?
		prefix := header_prefix(data, hdr_start, format)
		short_name := parse_c_string(data, hdr_start, NAME_FIELD)

		if not prefix.is_empty() {
			var b = BytesBuilder()
			b.reserve(prefix.length() + 1 + short_name.length())
			b.append_bytes(prefix)
			b.append(47)
			b.append_bytes(short_name)
			item.name = b.build()
		} else {
			item.name = short_name
		}

		item.typeflag = data.get(hdr_start + 156).to_int()
		item.size = hdr_size

		var declared UInt = 0
		if not is_header_only(item.typeflag) { declared = item.size }
		r.pad = padding(declared)

		if item.typeflag == TYPE_X_HEADER or item.typeflag == TAR_TYPE_X_GLOBAL {
			if declared > MAX_SPECIAL { return error(invalid_data()) }

			bstart := take_bytes(data, r, declared)
			if bstart == null { return error(invalid_data()) }

			body := data.view(bstart, bstart + declared).clone()
			pax = parse_pax(body)?
			have_pax = item.typeflag == TYPE_X_HEADER

			if item.typeflag == TAR_TYPE_X_GLOBAL {
				if not merge_pax(item, pax) { return error(invalid_data()) }

				item.typeflag = TAR_TYPE_X_GLOBAL
				item.size = 0
				item.start = r.pos
				item.length = 0
				item.truncated = false
				return ok(item)
			}

			continue
		}

		if item.typeflag == TYPE_GNU_LONG_NAME or item.typeflag == TYPE_GNU_LONG_LINK {
			if declared > MAX_SPECIAL { return error(invalid_data()) }

			bstart := take_bytes(data, r, declared)
			if bstart == null { return error(invalid_data()) }

			if item.typeflag == TYPE_GNU_LONG_NAME {
				parsed_long := parse_c_string(data, bstart, declared)

				if not parsed_long.is_empty() {
					long_name = parsed_long
					has_long_name = true
				}
			}

			continue
		}

		old_sparse := item.typeflag == TYPE_GNU_SPARSE
		if have_pax {
			if not merge_pax(item, pax) { return error(invalid_data()) }
		}

		if has_long_name {
			item.name = long_name
			long_name = Bytes([])
			has_long_name = false
		}

		if item.typeflag == TAR_TYPE_REG_A {
			if (
				not item.name.is_empty()
				and item.name.get(item.name.length() - 1).to_int() == 47
			) {
				item.typeflag = TAR_TYPE_DIR
			} else {
				item.typeflag = TAR_TYPE_REG
			}
		}

		var body_size UInt = 0
		if not is_header_only(item.typeflag) { body_size = item.size }
		if (old_sparse and format != FORMAT_GNU) {
			return error(invalid_data())
		}

		r.pad = padding(body_size)
		place_data(data, r, item, body_size)
		return ok(item)
	}
}

// ---- writing ----

fn make_zero_block() BytesBuilder {
	var blk = BytesBuilder()
	blk.reserve(BLOCK)
	for ignored in 0..BLOCK {
		blk.append(0)
	}
	return blk
}

fn put_string(var blk BytesBuilder, offset, field_length UInt, s Bytes) Void {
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

fn put_octal(var blk BytesBuilder, offset, field_length, val UInt) Void {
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

fn finish_block(var blk BytesBuilder) Void {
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

fn split_ustar(name Bytes) SplitUstar? {
	var length UInt = name.length()
	if length <= NAME_FIELD or not is_ascii(name) { return null }

	if length > 156 {
		length = 156
	} else if name.get(length - 1).to_int() == 47 {
		length -= 1
	}

	var i UInt = length
	while i > 0 and name.get(i - 1).to_int() != 47 {
		i -= 1
	}
	if i == 0 { return null }

	i -= 1

	suffix_length := name.length() - i - 1
	if i == 0 or suffix_length > NAME_FIELD or suffix_length == 0 or i > PREFIX_FIELD {
		return null
	}

	return SplitUstar(
		prefix: name.view(0, i).clone(), suffix: name.view(i + 1, name.length()).clone()
	)
}

fn append_uint_decimal(var out BytesBuilder, value UInt) Void {
	text := f"{value}".to_bytes()
	out.append_bytes(text)
}

fn append_pax_record(var out BytesBuilder, key, value Bytes) Void {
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

fn pax_header_name(name Bytes) Bytes {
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
	parts := [dir, "PaxHeaders.0".to_bytes(), file]
	var stack List[Bytes] = []

	for part in parts {
		var start UInt = 0
		plen := part.length()

		for i in 0..(plen + 1) {
			if i < plen and part.get(i).to_int() != 47 { continue }

			seg := part.view(start, i).clone()
			start = i + 1
			if seg.is_empty() or (seg.length() == 1 and seg.get(0).to_int() == 46) {
				continue
			}

			if (
				seg.length() == 2 and seg.get(0).to_int() == 46
				and seg.get(1).to_int() == 46
			) {
				if not stack.is_empty() {
					last := stack[stack.length() - 1]

					if not (
						last.length() == 2 and last.get(0).to_int() == 46
						and last.get(1).to_int() == 46
					) {
						void stack.pop()
						continue
					}
				}
			}

			stack.append(seg)
		}
	}

	var out = BytesBuilder()

	for i in 0..stack.length() {
		if i > 0 { out.append(47) }
		out.append_bytes(stack[i])
	}

	return out.build()
}

fn append_ascii(s Bytes, limit UInt) Bytes {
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

fn pad_block(var out BytesBuilder) Void {
	for ignored in 0..padding(out.length()) {
		out.append(0)
	}
}

fn common_fields(var blk BytesBuilder, mode, size UInt, flag Int, devices Bool) Void {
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

fn raw_pax(var out BytesBuilder, name, data Bytes) Void {
	var blk = make_zero_block()
	put_string(blk, 0, NAME_FIELD, name)
	common_fields(blk, 0, data.length(), TYPE_X_HEADER, false)
	out.append_bytes(blk.build())
	out.append_bytes(data)
	pad_block(out)
}

export fn tar_write_entry(var out BytesBuilder, name, data Bytes, directory Bool) Bool {
	var size UInt = 0
	if not directory { size = data.length() }
	if size >= MAX_USTAR_SIZE { return false }

	var blk = make_zero_block()
	split := split_ustar(name)

	if (name.length() <= NAME_FIELD and is_ascii(name)) or split != null {
		if split != null {
			put_string(blk, 0, NAME_FIELD, split.suffix)
			put_string(blk, 345, PREFIX_FIELD, split.prefix)
		} else {
			put_string(blk, 0, NAME_FIELD, name)
		}
	} else {
		var record = BytesBuilder()
		append_pax_record(record, "path".to_bytes(), name)

		joined := pax_header_name(name)
		var pax_name = append_ascii(joined, NAME_FIELD)
		while (
			not pax_name.is_empty()
			and pax_name.get(pax_name.length() - 1).to_int() == 47
		) {
			pax_name = pax_name.view(0, pax_name.length() - 1).clone()
		}
		raw_pax(out, pax_name, record.build())

		ascii := append_ascii(name, name.length())
		put_string(blk, 0, NAME_FIELD, ascii)
	}

	var mode UInt = 384
	if directory { mode = 448 }

	flag := if directory { TAR_TYPE_DIR } else { TAR_TYPE_REG }
	common_fields(blk, mode, size, flag, true)
	out.append_bytes(blk.build())
	if not directory {
		out.append_bytes(data)
	}
	pad_block(out)
	return true
}

export fn tar_finish(var out BytesBuilder) Void {
	for ignored in 0..(2 * BLOCK) {
		out.append(0)
	}
}

import (
	Bytes, BytesBuilder from "@std/bytes.ms",

	invalid_data from "@std/internal/runtime/errors.ms",
)

export BLOCK UInt := 512
export NAME_FIELD UInt := 100
export PREFIX_FIELD UInt := 155
MAX_SPECIAL UInt := 1048576
export MAX_USTAR_SIZE UInt := 8589934592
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
export TYPE_X_HEADER := 120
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

fn u64_of(n Int) UInt64 {
	return n.to_uint64() or 0
}

fn int_of(x UInt64) Int {
	return x.to_int() or 0
}

fn u64_max() UInt64 {
	return (u64_of(9223372036854775807) * u64_of(2) + u64_of(1))
}

fn i64_max_u64() UInt64 {
	return I64_MAX
}

fn u64_to_i64_wrapping(x UInt64) Int {
	if x <= i64_max_u64() { return int_of(x) }

	inv := u64_max() - x
	return -int_of(inv) - 1
}

// The bytes of data after the header of `item`: none for links, devices and the like.
fn body_size_of(item &TarItem) UInt {
	return if is_header_only(item.typeflag) { 0 } else { item.size }
}

fn is_header_only(typeflag Int) Bool {
	return typeflag >= 49 and typeflag <= 54
}

export fn padding(size UInt) UInt {
	rem := size % BLOCK
	if rem == 0 { return 0 }

	return BLOCK - rem
}

fn is_zero_block(data &Bytes, start UInt) Bool {
	for i in 0..BLOCK {
		if data.get(start + i).to_int() != 0 { return false }
	}
	return true
}

fn parse_c_string(data &Bytes, start, width UInt) Bytes {
	var end UInt = start
	limit := start + width
	while end < limit and data.get(end).to_int() != 0 {
		end += 1
	}
	return data.view(start, end).clone()
}

fn bytes_eq(a, b &Bytes) Bool {
	if a.length() != b.length() { return false }

	for i in 0..a.length() {
		if a.get(i) != b.get(i) { return false }
	}
	return true
}

fn bytes_has_byte(s &Bytes, byte_val Int) Bool {
	for i in 0..s.length() {
		if s.get(i).to_int() == byte_val { return true }
	}
	return false
}

fn bytes_starts_with(s, prefix &Bytes) Bool {
	if s.length() < prefix.length() { return false }

	for i in 0..prefix.length() {
		if s.get(i) != prefix.get(i) { return false }
	}
	return true
}

fn spans_ascii_eq(data &Bytes, start UInt, expected &Bytes) Bool {
	if start + expected.length() > data.length() { return false }

	for i in 0..expected.length() {
		if data.get(start + i) != expected.get(i) { return false }
	}
	return true
}

export fn is_ascii(s &Bytes) Bool {
	for i in 0..s.length() {
		b := s.get(i).to_int()
		if b >= 128 or b == 0 { return false }
	}

	return true
}

fn is_pad_byte(c Int) Bool {
	return c == 32 or c == 0
}

// The field `data[start..start + width]` without the spaces and NULs around it, up to
// its first NUL.
fn trimmed_field(data &Bytes, start, width UInt) Bytes {
	var from UInt = start
	var end UInt = start + width
	while from < end and is_pad_byte(data.get(from).to_int()) { from += 1 }
	while end > from and is_pad_byte(data.get(end - 1).to_int()) { end -= 1 }
	return parse_c_string(data, from, end - from)
}

fn parse_octal(data &Bytes, start, width UInt) Int! {
	s := trimmed_field(data, start, width)
	limit := (u64_max() - u64_of(7)) / u64_of(8)
	eight := u64_of(8)
	var x = u64_of(0)

	for i in 0..s.length() {
		ch := s.get(i).to_int()
		if ch < 48 or ch > 55 or x > limit { return error(invalid_data()) }

		x = x * eight + u64_of(ch - 48)
	}

	return ok(u64_to_i64_wrapping(x))
}

// Reads the binary number of a field whose first byte has its high bit set: big-endian
// two's complement, with `lead` bit 6 marking a negative number.
fn parse_base256(data &Bytes, start, width UInt, lead Int) Int! {
	inverse := if (lead & 64) != 0 { 255 } else { 0 }
	top_limit := u64_of(72057594037927935)
	mult256 := u64_of(256)
	var x = u64_of(0)

	for i in 0..width {
		c := (data.get(start + i).to_int() ^ inverse) & (if i == 0 { 127 } else { 255 })
		if x > top_limit { return error(invalid_data()) }

		x = x * mult256 + u64_of(c)
	}

	if x > i64_max_u64() { return error(invalid_data()) }

	return ok(if inverse == 255 { -int_of(x) - 1 } else { int_of(x) })
}

fn parse_numeric(data &Bytes, start, width UInt) Int! {
	if width == 0 { return ok(0) }

	lead := data.get(start).to_int()
	if (lead & 128) == 0 { return parse_octal(data, start, width) }

	return parse_base256(data, start, width, lead)
}

fn checksums_match(data &Bytes, start UInt, expected Int) Bool {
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

fn block_format(data &Bytes, start UInt) Int {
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

// Checks that each (offset, width) pair of `fields` holds a number.
fn check_numbers(data &Bytes, start UInt, fields &List[UInt]) Void! {
	var k UInt = 0

	while k < fields.length() {
		void parse_numeric(data, start + fields[k], fields[k + 1])?
		k += 2
	}
}

fn validate_fields(data &Bytes, start UInt, format Int) UInt! {
	size := parse_numeric(data, start + 124, 12)?
	check_numbers(data, start, [100, 8, 108, 8, 116, 8, 136, 12])?
	if size.to_uint64() == null { return error(invalid_data()) }
	if format == FORMAT_V7 { return ok(size.to_uint64() or 0) }

	check_numbers(data, start, [329, 8, 337, 8])?
	if format == FORMAT_STAR { check_numbers(data, start, [476, 12, 488, 12])? }
	return ok(size.to_uint64() or 0)
}

fn times_ok(data &Bytes, start, width UInt) Bool {
	if data.get(start).to_int() == 0 { return true }
	return parse_numeric(data, start, width).is_ok()
}

fn header_prefix(data &Bytes, start UInt, format Int) Bytes {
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

// A decimal number's sign and where its digits start.
type Sign {
	negative Bool
	digits_at UInt
}

fn decimal_sign(s &Bytes) Sign {
	if s.is_empty() { return Sign(negative: false, digits_at: 0) }

	first := s.get(0).to_int()
	if first != 43 and first != 45 { return Sign(negative: false, digits_at: 0) }

	return Sign(negative: first == 45, digits_at: 1)
}

fn parse_dec(s &Bytes) Int! {
	sign := decimal_sign(s)
	if sign.digits_at >= s.length() { return error(invalid_data()) }

	ten := u64_of(10)
	limit := (u64_max() - u64_of(9)) / ten
	var x = u64_of(0)

	for i in sign.digits_at..s.length() {
		ch := s.get(i).to_int()
		if ch < 48 or ch > 57 or x > limit { return error(invalid_data()) }

		x = x * ten + u64_of(ch - 48)
	}

	return signed_magnitude(x, sign.negative)
}

// The number with magnitude `x` and the given sign, when it fits an `Int`.
fn signed_magnitude(x UInt64, negative Bool) Int! {
	max_mag := if negative { i64_max_u64() + u64_of(1) } else { i64_max_u64() }
	if x > max_mag { return error(invalid_data()) }
	if not negative { return ok(int_of(x)) }
	if x == max_mag { return ok(-9223372036854775807 - 1) }

	return ok(-(int_of(x)))
}

fn pax_valid_record(key, value &Bytes) Bool {
	if key.is_empty() or bytes_has_byte(key, 61) { return false }

	value_key := (
		bytes_eq(key, "path".to_bytes()) or bytes_eq(key, "linkpath".to_bytes())
		or bytes_eq(key, "uname".to_bytes()) or bytes_eq(key, "gname".to_bytes())
	)
	if value_key { return not bytes_has_byte(value, 0) }

	return not bytes_has_byte(key, 0)
}

// Where a PAX record's `key=value` body lies in the extended header text, and where the
// record ends.
type PaxSpan {
	key_start, eq, value_end, next UInt
}

// Finds the record that starts at `s[at]`: a decimal length, a space, `key=value`, and
// a newline, the length counting the whole record.
fn pax_span(s &Bytes, at UInt) PaxSpan! {
	space := find_byte(s, at, s.length(), 32)
	if space >= s.length() { return error(invalid_data()) }

	n := pax_length(s, at, space)?
	space_rel := space - at
	rem := s.length() - at
	body_len := n - (space_rel + 1)
	if body_len == 0 or space_rel + 1 + body_len > rem { return error(invalid_data()) }
	if s.get(space + body_len).to_int() != 10 { return error(invalid_data()) }

	rec_end := space + body_len
	eq := find_byte(s, space + 1, rec_end, 61)
	if eq >= rec_end { return error(invalid_data()) }

	return ok(PaxSpan(key_start: space + 1, eq: eq, value_end: rec_end, next: at + n))
}

// The decimal length of the record at `s[at]`, whose length field ends at `space`: at
// least the length field and a minimal body, and within the rest of `s`.
fn pax_length(s &Bytes, at, space UInt) UInt! {
	n := parse_dec(s.view(at, space).clone())?.to_uint64() or 0
	if n < 5 or n > s.length() - at or n < space - at + 1 {
		return error(invalid_data())
	}

	return ok(n)
}

// The first index in `s[from..to]` holding `byte`, or `to` when none does.
fn find_byte(s &Bytes, from, to UInt, byte Int) UInt {
	var at UInt = from
	while at < to and s.get(at).to_int() != byte { at += 1 }
	return at
}

// Whether the sparse-map record `key` is the one expected next: offsets and byte counts
// alternate, and a value holds no comma.
fn sparse_record_ok(key, value &Bytes, seen Int) Bool {
	is_off := bytes_eq(key, "GNU.sparse.offset".to_bytes())
	want_offset := seen % 2 == 0
	if want_offset != is_off { return false }

	return not bytes_has_byte(value, 44)
}

fn parse_pax(s &Bytes) List[PaxRecord]! {
	var out List[PaxRecord] = []
	var at UInt = 0
	var sparse_seen = 0

	while at < s.length() {
		span := pax_span(s, at)?
		key := s.view(span.key_start, span.eq).clone()
		value := s.view(span.eq + 1, span.value_end).clone()
		if not pax_valid_record(key, value) { return error(invalid_data()) }

		at = span.next

		is_sparse := (
			bytes_eq(key, "GNU.sparse.offset".to_bytes())
			or bytes_eq(key, "GNU.sparse.numbytes".to_bytes())
		)

		if not is_sparse {
			out.append(PaxRecord(key: key, value: value))
			continue
		}

		if not sparse_record_ok(key, value, sparse_seen) {
			return error(invalid_data())
		}

		sparse_seen += 1
		out.append(PaxRecord(key: "GNU.sparse.map".to_bytes(), value: Bytes([])))
	}

	return ok(out)
}

fn parse_pax_time(s &Bytes) Bool {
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

// Whether the PAX field `key` is a time (`atime`, `mtime` or `ctime`).
fn is_pax_time_key(key &Bytes) Bool {
	return (
		bytes_eq(key, "atime".to_bytes()) or bytes_eq(key, "mtime".to_bytes())
		or bytes_eq(key, "ctime".to_bytes())
	)
}

fn merge_record(var item &TarItem, record &PaxRecord) Bool {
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
	if is_pax_time_key(key) { return parse_pax_time(val) }
	if not bytes_eq(key, "size".to_bytes()) { return true }

	parsed := parse_dec(val)
	if parsed.is_error() { return false }

	size := parsed.get_or(0).to_uint64()
	if size == null { return false }

	item.size = size
	return true
}

fn merge_pax(var item &TarItem, records &List[PaxRecord]) Bool {
	var sparse = false
	sparse_prefix := "GNU.sparse.".to_bytes()

	for rec in records {
		if not merge_record(item, rec) { return false }

		if bytes_starts_with(rec.key, sparse_prefix) { sparse = true }
	}

	if sparse { item.typeflag = TYPE_GNU_SPARSE }
	return true
}

fn take_bytes(data &Bytes, var r &TarReader, n UInt) UInt? {
	if n == NO_POS or n > data.length() - r.pos { return null }

	start := r.pos
	r.pos += n
	return start
}

fn place_data(data &Bytes, var r &TarReader, var item &TarItem, body_size UInt) Void {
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

// What the extended headers before an entry say about it.
type Pending {
	pax List[PaxRecord]
	have_pax, has_long_name Bool
	long_name Bytes
}

// The start of the next header block, or nothing at the end of the archive; the end is
// one zero block, or two.
fn next_header(data &Bytes, var r &TarReader) UInt?! {
	if take_bytes(data, r, r.pad) == null { return ok(null) }

	r.pad = 0
	if r.pos >= data.length() { return ok(null) }

	hdr_start := take_bytes(data, r, BLOCK)
	if hdr_start == null { return error(invalid_data()) }
	if not is_zero_block(data, hdr_start) { return ok(hdr_start) }

	check_end_marker(data, r)?
	return ok(null)
}

// Checks the second zero block that ends an archive, when there is more data.
fn check_end_marker(data &Bytes, var r &TarReader) Void! {
	if r.pos >= data.length() { return ok() }

	second := take_bytes(data, r, BLOCK)
	if second == null or not is_zero_block(data, second) {
		return error(invalid_data())
	}
}

// The entry a header block describes, before extended headers adjust it.
fn header_item(data &Bytes, hdr_start UInt, format Int, size UInt) TarItem {
	prefix := header_prefix(data, hdr_start, format)
	short_name := parse_c_string(data, hdr_start, NAME_FIELD)
	var item = empty_tar_item()
	item.typeflag = data.get(hdr_start + 156).to_int()
	item.size = size

	if prefix.is_empty() {
		item.name = short_name
		return item
	}

	var b = BytesBuilder()
	b.reserve(prefix.length() + 1 + short_name.length())
	b.append_bytes(prefix)
	b.append(47)
	b.append_bytes(short_name)
	item.name = b.build()
	return item
}

// Takes the `declared` bytes of a special entry's body and returns where they start.
fn special_body(data &Bytes, var r &TarReader, declared UInt) UInt! {
	if declared > MAX_SPECIAL { return error(invalid_data()) }

	bstart := take_bytes(data, r, declared)
	if bstart == null { return error(invalid_data()) }

	return ok(bstart)
}

// Reads a PAX extended header. A local one is kept for the next entry; a global one is
// an entry of its own, returned as `true` with `item` set up for it.
fn read_pax(
	data &Bytes, var r &TarReader, var item &TarItem, declared UInt,
	var pending &Pending
) Bool! {
	bstart := special_body(data, r, declared)?
	pending.pax = parse_pax(data.view(bstart, bstart + declared).clone())?
	pending.have_pax = item.typeflag == TYPE_X_HEADER
	if item.typeflag != TAR_TYPE_X_GLOBAL { return ok(false) }
	if not merge_pax(item, pending.pax) { return error(invalid_data()) }

	item.size = 0
	item.start = r.pos
	item.length = 0
	item.truncated = false
	return ok(true)
}

// Reads a GNU long name or long link entry; a long name is kept for the next entry.
fn read_long(
	data &Bytes, var r &TarReader, item &TarItem, declared UInt, var pending &Pending
) Void! {
	bstart := special_body(data, r, declared)?
	if item.typeflag != TYPE_GNU_LONG_NAME { return ok() }

	parsed_long := parse_c_string(data, bstart, declared)
	if parsed_long.is_empty() { return ok() }

	pending.long_name = parsed_long
	pending.has_long_name = true
}

// Whether `typeflag` marks a PAX extended header.
fn is_pax_header(typeflag Int) Bool {
	return typeflag == TYPE_X_HEADER or typeflag == TAR_TYPE_X_GLOBAL
}

// The type of an old-style entry: a directory when its name ends in a slash, else a
// regular file.
fn old_style_type(name &Bytes) Int {
	if name.is_empty() or name.get(name.length() - 1).to_int() != 47 {
		return TAR_TYPE_REG
	}
	return TAR_TYPE_DIR
}

// Applies what the extended headers said to the entry that follows them, and places its
// data.
fn finish_item(
	data &Bytes, var r &TarReader, var item &TarItem, format Int, pending &Pending
) Void! {
	old_sparse := item.typeflag == TYPE_GNU_SPARSE
	if pending.have_pax and not merge_pax(item, pending.pax) {
		return error(invalid_data())
	}

	if pending.has_long_name { item.name = pending.long_name.clone() }
	if item.typeflag == TAR_TYPE_REG_A { item.typeflag = old_style_type(item.name) }

	body_size := body_size_of(item)
	if old_sparse and format != FORMAT_GNU {
		return error(invalid_data())
	}

	r.pad = padding(body_size)
	place_data(data, r, item, body_size)
}

// Reads the entry whose header block starts at `hdr_start`; returns nothing for an
// extended header, which only informs the entry after it.
fn read_entry(
	data &Bytes, var r &TarReader, hdr_start UInt, var pending &Pending
) TarItem?! {
	format := block_format(data, hdr_start)
	if format == FORMAT_UNKNOWN { return error(invalid_data()) }

	size := validate_fields(data, hdr_start, format)?
	var item = header_item(data, hdr_start, format, size)
	declared := body_size_of(item)
	r.pad = padding(declared)

	if is_pax_header(item.typeflag) or is_long_header(item.typeflag) {
		if read_extended(data, r, item, declared, pending)? { return ok(item) }
		return ok(null)
	}

	finish_item(data, r, item, format, pending)?
	return ok(item)
}

// Whether `typeflag` marks a GNU long name or long link entry.
fn is_long_header(typeflag Int) Bool {
	return typeflag == TYPE_GNU_LONG_NAME or typeflag == TYPE_GNU_LONG_LINK
}

// Reads a PAX or GNU long entry; returns whether it is a global header, which is an
// entry of its own.
fn read_extended(
	data &Bytes, var r &TarReader, var item &TarItem, declared UInt,
	var pending &Pending
) Bool! {
	if is_long_header(item.typeflag) {
		read_long(data, r, item, declared, pending)?
		return ok(false)
	}

	return read_pax(data, r, item, declared, pending)
}

export fn tar_next(data &Bytes, var r &TarReader) TarItem?! {
	var pending = Pending(
		pax: [], have_pax: false, has_long_name: false, long_name: Bytes([])
	)

	while true {
		hdr_start := next_header(data, r)?
		if hdr_start == null { return ok(null) }

		entry := read_entry(data, r, hdr_start, pending)?
		if entry != null { return ok(entry) }
	}
}

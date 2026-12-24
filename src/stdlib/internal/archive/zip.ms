// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	decode_first from "@std/data/utf8.ms",

	COMPRESS_DEFLATE, zlib_compress,
	zlib_decompress from "@std/internal/archive/compress.ms",
	invalid_data from "@std/internal/runtime/errors.ms",
)

fn put16(var out &BytesBuilder, value UInt) Void {
	out.append_uint16_le(value.to_uint16_wrapping())
}

fn put32(var out &BytesBuilder, value UInt) Void {
	out.append_uint32_le(value.to_uint32_wrapping())
}

FILE_HEADER_SIG UInt := 67324752
DIR_HEADER_SIG UInt := 33639248
DIR_END_SIG UInt := 101010256
DIR64_END_SIG UInt := 101075792
DIR64_LOC_SIG UInt := 117853008
DATA_DESC_SIG UInt := 134695760
FILE_HEADER_LEN UInt := 30
DIR_HEADER_LEN UInt := 46
DIR_END_LEN UInt := 22
DIR64_END_LEN UInt := 56
DIR64_LOC_LEN UInt := 20
CREATOR_FAT UInt := 0
CREATOR_UNIX UInt := 3
CREATOR_NTFS UInt := 11
CREATOR_VFAT UInt := 14
CREATOR_MAC UInt := 19
DEFLATE_LEVEL := 5
STORE_LIMIT UInt := 64
DOS_DATE UInt := 33
UNIX_1980 UInt := 315532800
EXTRA_LENGTH UInt := 9
U16_MAX UInt := 65535
U32_MAX UInt := 4294967295

export type ZipFile {
	name Bytes
	creator, flags, method UInt
	crc32 UInt32
	compressed_size, size UInt64
	attrs UInt32
	offset UInt
}

// What a zip member stands for; `Irregular` covers links and devices.
export enum ZipKind {
	Regular
	Directory
	Irregular
}

export type ZipMember {
	name, data Bytes
	directory Bool
}

fn u16le(data &Bytes, at UInt) UInt {
	return data.uint16_le(at).get_or(0).to_uint64()
}

fn u32le(data &Bytes, at UInt) UInt {
	return data.uint32_le(at).get_or(0).to_uint64()
}

fn u32le_u32(data &Bytes, at UInt) UInt32 {
	return data.uint32_le(at).get_or(0)
}

fn u64le_u64(data &Bytes, at UInt) UInt64 {
	return data.uint64_le(at).get_or(0)
}

fn find_end_in(data &Bytes, window UInt) UInt? {
	size := data.length()
	len := size.min(window)
	if len < DIR_END_LEN { return null }

	base := size - len
	sig := Bytes([b'P', b'K', 5, 6])
	var end = size - DIR_END_LEN + 4

	while end >= base + 4 {
		at := data.view(base, end).last_index_of(sig)
		if at == null { return null }

		pos := base + at
		if u16le(data, pos + DIR_END_LEN - 2) + DIR_END_LEN + at == len {
			return pos
		}

		end = pos + 3
	}

	return null
}

fn find_end(data &Bytes) UInt? {
	hit := find_end_in(data, 1024)
	if hit != null { return hit }
	if data.length() > 1024 { return find_end_in(data, 65 * 1024) }

	return null
}

// The zip64 values a directory header still needs from its extra field.
type Zip64Need {
	size, compressed, offset Bool
}

// A byte range of the archive.
type Span {
	start, end UInt
}

fn read_z64(view &Bytes, var at &UInt, var flag &Bool, var dst &UInt64) Bool {
	if not flag { return true }

	flag = false

	v := view.uint64_le(at)
	if v.is_error() { return false }

	dst = v.get()
	at += 8
	return true
}

// Reads the 8-byte values of one zip64 extra field into `file`, in the order size,
// compressed size, offset, for those still needed.
fn apply_field(data &Bytes, field &Span, var file &ZipFile, var need &Zip64Need) Bool {
	view := data.view(field.start, field.end)
	var at UInt = 0
	return (
		read_z64(view, at, need.size, file.size)
		and read_z64(view, at, need.compressed, file.compressed_size)
		and read_z64(view, at, need.offset, file.offset)
	)
}

// Applies the zip64 extra fields in `extra`; false when a needed value is missing.
fn apply_zip64(data &Bytes, extra &Span, var file &ZipFile, need &Zip64Need) Bool {
	var pos UInt = extra.start
	var left = need

	while extra.end - pos >= 4 {
		tag := u16le(data, pos)
		field_len := u16le(data, pos + 2)
		pos += 4
		if extra.end - pos < field_len { break }

		field := Span(start: pos, end: pos + field_len)
		pos = field.end
		if tag == 1 and not apply_field(data, field, file, left) { return false }
	}

	return not left.size and not left.compressed and not left.offset
}

// One central-directory header read.
enum DirRead {
	// A member, and where the next header starts.
	Entry(file ZipFile, next_pos UInt)
	// The directory ended.
	End
	// The directory is cut short.
	Short
	// The header is malformed.
	Malformed
}

fn read_dir_header(data &Bytes, pos, stop UInt) DirRead {
	if stop <= pos {
		return DirRead.End
	}

	rem := stop - pos
	if rem < DIR_HEADER_LEN {
		return DirRead.Short
	}
	if u32le(data, pos) != DIR_HEADER_SIG {
		return DirRead.Malformed
	}

	name_len := u16le(data, pos + 28)
	extra_len := u16le(data, pos + 30)
	comment_len := u16le(data, pos + 32)
	total := name_len + extra_len + comment_len
	csize32 := u32le(data, pos + 20)
	size32 := u32le(data, pos + 24)
	off32 := u32le(data, pos + 42)
	var file = ZipFile(
		name: Bytes([]), creator: u16le(data, pos + 4), flags: u16le(data, pos + 8),
		method: u16le(data, pos + 10), crc32: u32le_u32(data, pos + 16),
		compressed_size: csize32, size: size32, attrs: u32le_u32(data, pos + 38),
		offset: off32
	)
	rest_pos := pos + DIR_HEADER_LEN
	rest_len := stop - rest_pos

	if rest_len < total {
		eof := rest_len == 0 and total > 0
		return if eof { DirRead.End } else { DirRead.Short }
	}

	file.name = data.view(rest_pos, rest_pos + name_len).clone()

	extra := Span(start: rest_pos + name_len, end: rest_pos + name_len + extra_len)
	need := Zip64Need(
		size: size32 == U32_MAX, compressed: csize32 == U32_MAX,
		offset: off32 == U32_MAX
	)
	ok_zip64 := apply_zip64(data, extra, file, need)
	if not ok_zip64 { return DirRead.Malformed }

	return DirRead.Entry(file, rest_pos + total)
}

type EndRecord {
	records, size, offset UInt64
}

// True when the end record holds a value too large for it, which the zip64 end holds.
fn needs_zip64(end &EndRecord) Bool {
	return end.records == U16_MAX or end.size == U32_MAX or end.offset == U32_MAX
}

fn is_zip64_locator(data &Bytes, loc UInt) Bool {
	if u32le(data, loc) != DIR64_LOC_SIG { return false }
	return u32le(data, loc + 4) == 0 and u32le(data, loc + 16) == 1
}

fn is_zip64_end(data &Bytes, p UInt) Bool {
	if p > data.length() or data.length() - p < DIR64_END_LEN { return false }
	return u32le(data, p) == DIR64_END_SIG
}

fn read_zip64_end(data &Bytes, var end_offset &UInt, var end &EndRecord) Bool {
	if not needs_zip64(end) { return true }
	if end_offset < DIR64_LOC_LEN { return true }

	loc := end_offset - DIR64_LOC_LEN
	if loc + DIR64_LOC_LEN > data.length() { return false }
	if not is_zip64_locator(data, loc) { return true }

	p := u64le_u64(data, loc + 8)
	if p > data.length() or data.length() - p < DIR64_END_LEN { return false }

	end_offset = p
	if not is_zip64_end(data, p) { return false }

	end.records = u64le_u64(data, p + 32)
	end.size = u64le_u64(data, p + 40)
	end.offset = u64le_u64(data, p + 48)
	return true
}

// The signed shift between the offsets the archive records and where its parts
// actually are, or null when the end record points outside `data`.
fn directory_base(data &Bytes, end_offset UInt, end &EndRecord) Int? {
	if end.size > end_offset { return null }

	at := end_offset - end.size
	if at >= data.length() { return null }

	at_i := at.to_int()
	off_i := end.offset.to_int()
	if at_i == null or off_i == null { return null }

	var base = at_i - off_i
	if base > 0 and end.offset <= data.length() {
		if is_entry(read_dir_header(data, end.offset, data.length())) { base = 0 }
	}
	return base
}

// The counts of the end-of-directory record whose fields start at `b`.
fn end_record(data &Bytes, b UInt) EndRecord {
	return EndRecord(
		records: u16le(data, b + 6), size: u32le(data, b + 8),
		offset: u32le(data, b + 12)
	)
}

// An offset moved by the signed `base`; an offset moved outside UInt range becomes the
// largest word, which no read accepts.
fn shifted(offset UInt, base Int) UInt {
	if base >= 0 {
		add := base.to_uint64() or 0
		if offset > 18446744073709551615 - add { return 18446744073709551615 }

		return offset + add
	}

	if base == -9223372036854775807 - 1 { return 18446744073709551615 }

	back := (0 - base).to_uint64() or 0
	if offset < back { return 18446744073709551615 }

	return offset - back
}

fn is_entry(read &DirRead) Bool {
	return match read {
		Entry(_, _) => true
		_ => false
	}
}

// The members of the central directory at `start`, with offsets moved by `base`.
fn read_directory(data &Bytes, start UInt, base Int) List[ZipFile]! {
	var files List[ZipFile] = []
	var rd_pos UInt = start

	while true {
		match read_dir_header(data, rd_pos, data.length()) {
			Entry(file, next_pos) => {
				var f = file
				f.offset = shifted(f.offset, base)
				files.append(f)
				rd_pos = next_pos
			}
			End => return error(invalid_data())
			Short => break
			Malformed => break
		}
	}

	return ok(files)
}

export fn zip_open(data &Bytes) List[ZipFile]! {
	end_at := find_end(data)
	if end_at == null { return error(invalid_data()) }

	var end = end_record(data, end_at + 4)
	var end_offset = end_at
	if not read_zip64_end(data, end_offset, end) { return error(invalid_data()) }

	base_opt := directory_base(data, end_offset, end)
	if base_opt == null { return error(invalid_data()) }

	base := base_opt
	start := shifted(end.offset, base)
	files := read_directory(data, start, base)?
	low_count := files.length() % 65536
	if low_count != end.records % 65536 { return error(invalid_data()) }

	return ok(files)
}

fn mode_is_irregular(mode Int) Bool {
	return (
		mode == 24576 or mode == 8192 or mode == 4096 or mode == 40960 or mode == 49152
	)
}

// Whether the archive's creator system records Unix modes.
fn is_unix_creator(creator UInt) Bool {
	return creator == CREATOR_UNIX or creator == CREATOR_MAC
}

export fn zip_kind(file &ZipFile) ZipKind {
	var is_dir = false
	var irregular = false
	creator := file.creator / 256

	if is_unix_creator(creator) {
		mode := (file.attrs.to_int() >> 16) & 61440
		irregular = mode_is_irregular(mode)
		is_dir = mode == 16384
	} else if (
		creator == CREATOR_NTFS or creator == CREATOR_VFAT or creator == CREATOR_FAT
	) {
		is_dir = (file.attrs & 16) != 0
	}

	directory := is_dir or is_dir_name(file)
	if directory { return ZipKind.Directory }

	return if irregular { ZipKind.Irregular } else { ZipKind.Regular }
}

fn is_dir_name(file &ZipFile) Bool {
	return (not file.name.is_empty() and file.name.get(file.name.length() - 1) == b'/')
}

fn body_offset(file &ZipFile, data &Bytes) UInt? {
	if (file.offset > data.length() or data.length() - file.offset < FILE_HEADER_LEN) {
		return null
	}
	if u32le(data, file.offset) != FILE_HEADER_SIG { return null }

	return (
		file.offset + FILE_HEADER_LEN + u16le(data, file.offset + 26)
		+ u16le(data, file.offset + 28)
	)
}

// Compression methods and general-purpose flag bits of the ZIP format.
METHOD_STORED UInt := 0
METHOD_DEFLATE UInt := 8
FLAG_DATA_DESCRIPTOR UInt := 8
FLAG_UTF8_NAME UInt := 2048

export fn zip_check_open(file &ZipFile, data &Bytes) Bool {
	if body_offset(file, data) == null { return false }
	return (
		is_dir_name(file) or file.method == METHOD_STORED
		or file.method == METHOD_DEFLATE
	)
}

fn member_bytes(file &ZipFile, stored Bytes) Bytes! {
	if file.method == METHOD_STORED {
		if (stored.length() != file.compressed_size or file.compressed_size > file.size) {
			return error(invalid_data())
		}
		return ok(stored)
	}

	res := zlib_decompress(stored, COMPRESS_DEFLATE, file.size)
	if res.is_error() { return error(invalid_data()) }

	return res
}

// Checks the CRC a data descriptor after the member's `body` records.
fn descriptor_crc_ok(file &ZipFile, data &Bytes, body UInt, sum UInt32) Bool {
	csize := file.compressed_size
	if csize > data.length() or body > data.length() - csize { return false }

	at := body + csize
	avail := (data.length() - at).min(16)
	signed_desc := avail >= 4 and u32le(data, at) == DATA_DESC_SIG
	crc_at UInt := if signed_desc { 4 } else { 0 }
	need UInt := if signed_desc { 16 } else { 12 }
	return (
		avail >= need and u32le_u32(data, at + crc_at) == file.crc32
		and sum == file.crc32
	)
}

fn crc_ok(file &ZipFile, data &Bytes, body UInt, sum UInt32) Bool {
	if (file.flags & FLAG_DATA_DESCRIPTOR) == 0 { return sum == file.crc32 }
	return descriptor_crc_ok(file, data, body, sum)
}

// The member's stored bytes, cut short at the end of the archive.
fn stored_bytes(file &ZipFile, data &Bytes, body UInt) Bytes {
	var avail_len UInt = 0
	if body <= data.length() { avail_len = data.length() - body }

	stored_len := file.compressed_size.min(avail_len)
	if stored_len == 0 { return Bytes([]) }

	return data.view(body, body + stored_len).clone()
}

export fn zip_read(file &ZipFile, data &Bytes) Bytes! {
	body_opt := body_offset(file, data)
	if body_opt == null { return error(invalid_data()) }

	body := body_opt

	if is_dir_name(file) {
		if file.size != 0 { return error(invalid_data()) }
		return ok(Bytes([]))
	}

	stored := stored_bytes(file, data, body)
	content := member_bytes(file, stored)?
	if content.length() != file.size { return error(invalid_data()) }
	if not crc_ok(file, data, body, crc32(content)) { return error(invalid_data()) }

	return ok(content)
}

// ---- writing ----

fn put_zeros(var out &BytesBuilder, count UInt) Void {
	for ignored in 0..count {
		out.append(0)
	}
}

fn put_extra(var out &BytesBuilder) Void {
	put16(out, 21589)
	put16(out, 5)
	out.append(1)
	put32(out, UNIX_1980)
}

fn needs_utf8_flag(name &Bytes) Bool {
	var at UInt = 0
	n := name.length()

	while at < n {
		item := decode_first(name, at).scalar()

		if item != null {
			if item.scalar < 32 or item.scalar > 125 or item.scalar == 92 {
				return true
			}

			at += item.width
		} else {
			return false
		}
	}

	return false
}

type ZipWriteRecord {
	flags, method UInt
	crc UInt32
	compressed_size, size, offset UInt
	attrs UInt32
	zip64 Bool
}

fn member_body(m &ZipMember, var body &BytesBuilder) UInt! {
	if m.directory { return ok(METHOD_STORED) }

	if m.data.length() < STORE_LIMIT {
		body.append_bytes(m.data)
		return ok(METHOD_STORED)
	}

	packed := zlib_compress(m.data, COMPRESS_DEFLATE, DEFLATE_LEVEL, null)?
	body.append_bytes(packed)
	return ok(METHOD_DEFLATE)
}

// Appends the data descriptor that follows a member's body.
fn put_descriptor(
	var out &BytesBuilder, crc UInt32, compressed_size, size UInt, zip64 Bool
) Void {
	put32(out, DATA_DESC_SIG)
	out.append_uint32_le(crc)

	if zip64 {
		out.append_uint64_le(compressed_size)
		out.append_uint64_le(size)
	} else {
		put32(out, compressed_size)
		put32(out, size)
	}
}

fn write_member(var out &BytesBuilder, m &ZipMember) ZipWriteRecord! {
	var body = BytesBuilder()
	var flags UInt = 0
	if needs_utf8_flag(m.name) { flags = FLAG_UTF8_NAME }

	offset := out.length()
	method := member_body(m, body)?
	var crc UInt32 = 0
	var size UInt = 0

	if not m.directory {
		flags += FLAG_DATA_DESCRIPTOR
		crc = crc32(m.data)
		size = m.data.length()
	}

	compressed_size := body.length()
	zip64 := compressed_size >= U32_MAX or size >= U32_MAX
	put32(out, FILE_HEADER_SIG)
	put16(out, if zip64 { 45 } else { 20 })
	put16(out, flags)
	put16(out, method)
	put16(out, 0)
	put16(out, DOS_DATE)
	put_zeros(out, 12)
	put16(out, m.name.length())
	put16(out, EXTRA_LENGTH)
	out.append_bytes(m.name)
	put_extra(out)
	out.append_bytes(body.build())
	if not m.directory { put_descriptor(out, crc, compressed_size, size, zip64) }

	dir_attr UInt32 := 1103101968
	file_attr UInt32 := 2172649472
	attrs := if m.directory { dir_attr } else { file_attr }
	return ok(ZipWriteRecord(
		flags: flags, method: method, crc: crc, compressed_size: compressed_size,
		size: size, offset: offset, attrs: attrs, zip64: zip64
	))
}

fn zip64_dir_len(need_sizes, need_offset Bool) UInt {
	var n UInt = 0
	if need_sizes { n += 16 }
	if need_offset { n += 8 }
	return n
}

fn write_zip64_dir_extra(
	var out &BytesBuilder, r &ZipWriteRecord, need_sizes, need_offset Bool, z64_len UInt
) Void {
	put16(out, 1)
	put16(out, z64_len)

	if need_sizes {
		out.append_uint64_le(r.size)
		out.append_uint64_le(r.compressed_size)
	}

	if need_offset { out.append_uint64_le(r.offset) }
}

fn write_dir_record(var out &BytesBuilder, m &ZipMember, r &ZipWriteRecord) Void {
	need_sizes := r.zip64
	need_offset := r.offset >= U32_MAX
	big := need_sizes or need_offset
	put32(out, DIR_HEADER_SIG)
	put16(out, 788)
	put16(out, if big { 45 } else { 20 })
	put16(out, r.flags)
	put16(out, r.method)
	put16(out, 0)
	put16(out, DOS_DATE)
	out.append_uint32_le(r.crc)
	put32(out, if need_sizes { U32_MAX } else { r.compressed_size })
	put32(out, if need_sizes { U32_MAX } else { r.size })
	put16(out, m.name.length())

	z64_len := zip64_dir_len(need_sizes, need_offset)
	extra_len := EXTRA_LENGTH + (if big { 4 + z64_len } else { 0 })
	put16(out, extra_len)
	put16(out, 0)
	put_zeros(out, 4)
	out.append_uint32_le(r.attrs)
	put32(out, if need_offset { U32_MAX } else { r.offset })
	out.append_bytes(m.name)
	put_extra(out)
	if big { write_zip64_dir_extra(out, r, need_sizes, need_offset, z64_len) }
}

fn write_end(var out &BytesBuilder, count, start, end_pos UInt) Void {
	var records = count
	var size = end_pos - start
	var offset = start

	if records >= U16_MAX or size >= U32_MAX or offset >= U32_MAX {
		put32(out, DIR64_END_SIG)
		out.append_uint64_le(DIR64_END_LEN - 12)
		put16(out, 45)
		put16(out, 45)
		put32(out, 0)
		put32(out, 0)
		out.append_uint64_le(records)
		out.append_uint64_le(records)
		out.append_uint64_le(size)
		out.append_uint64_le(offset)
		put32(out, DIR64_LOC_SIG)
		put32(out, 0)
		out.append_uint64_le(end_pos)
		put32(out, 1)
		records = U16_MAX
		size = U32_MAX
		offset = U32_MAX
	}

	put32(out, DIR_END_SIG)
	put_zeros(out, 4)
	put16(out, records)
	put16(out, records)
	put32(out, size)
	put32(out, offset)
	put16(out, 0)
}

export fn zip_pack(var out &BytesBuilder, members &List[ZipMember]) Void! {
	var records = List[ZipWriteRecord](reserve: members.length())
	for m in members {
		records.append(write_member(out, m)?)
	}

	start := out.length()
	for i in 0..members.length() {
		write_dir_record(out, members[i], records[i])
	}
	write_end(out, members.length(), start, out.length())
}

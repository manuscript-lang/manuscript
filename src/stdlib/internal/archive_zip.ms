// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	decode_first from "@std/data/utf8.ms",

	zlib_compress, zlib_decompress from "@std/internal/compress.ms",
	invalid_data from "@std/internal/errors.ms",
	msrt_bits_wrapping_add from "@std/internal/math.ms",
)

FILE_HEADER_SIG := 67324752
DIR_HEADER_SIG := 33639248
DIR_END_SIG := 101010256
DIR64_END_SIG := 101075792
DIR64_LOC_SIG := 117853008
DATA_DESC_SIG := 134695760
FILE_HEADER_LEN := 30
DIR_HEADER_LEN := 46
DIR_END_LEN := 22
DIR64_END_LEN := 56
DIR64_LOC_LEN := 20
CREATOR_FAT := 0
CREATOR_UNIX := 3
CREATOR_NTFS := 11
CREATOR_VFAT := 14
CREATOR_MAC := 19
COMPRESS_DEFLATE := 2
DEFLATE_LEVEL := 5
STORE_LIMIT := 64
DOS_DATE := 33
UNIX_1980 := 315532800
EXTRA_LENGTH := 9
U16_MAX := 65535
U32_MAX := 4294967295
I64_MAX := 9223372036854775807

fn i64_max_u64() UInt64 {
	return I64_MAX.to_uint64() or 0
}

DIR_OK := 0
DIR_EOF := 1
DIR_SHORT := 2
DIR_FORMAT := 3

export type ZipFile {
	name Bytes
	creator, flags, method Int
	crc32 UInt32
	compressed_size, size UInt64
	attrs UInt32
	offset Int
}

export type ZipKind {
	regular, directory Bool
}

export type ZipMember {
	name, data Bytes
	directory Bool
}

fn u16le(data Bytes, at Int) Int {
	return data.get(at).to_int() + data.get(at + 1).to_int() * 256
}

fn u32le_int(data Bytes, at Int) Int {
	return (
		data.get(at).to_int() + data.get(at + 1).to_int() * 256
		+ data.get(at + 2).to_int() * 65536 + data.get(at + 3).to_int() * 16777216
	)
}

fn u32le_u32(data Bytes, at Int) UInt32 {
	return data.uint32_le(at).get_or(0.to_uint32() or 0)
}

fn u64le_u64(data Bytes, at Int) UInt64 {
	return data.uint64_le(at).get_or(0.to_uint64() or 0)
}

fn find_end_in(data Bytes, window Int) Int? {
	size := data.length()
	len := if window > size { size } else { window }
	base := size - len
	if len < DIR_END_LEN { return null }

	var at = len - DIR_END_LEN + 1

	while at > 0 {
		at -= 1

		pos := base + at

		if (
			data.get(pos).to_int() == 80 and data.get(pos + 1).to_int() == 75
			and data.get(pos + 2).to_int() == 5 and data.get(pos + 3).to_int() == 6
		) {
			comment := u16le(data, pos + DIR_END_LEN - 2)
			if comment + DIR_END_LEN + at > len { return null }

			return pos
		}
	}

	return null
}

fn find_end(data Bytes) Int? {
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
	start, end Int
}

// Reads the 8-byte values of one zip64 extra field into `file`, in the order size,
// compressed size, offset, for those still needed.
fn apply_field(data Bytes, field Span, var file ZipFile, var need Zip64Need) Bool {
	var at = field.start

	if need.size {
		need.size = false
		if field.end - at < 8 { return false }

		file.size = u64le_u64(data, at)
		at += 8
	}

	if need.compressed {
		need.compressed = false
		if field.end - at < 8 { return false }

		file.compressed_size = u64le_u64(data, at)
		at += 8
	}

	if need.offset {
		need.offset = false
		if field.end - at < 8 { return false }

		file.offset = u64le_u64(data, at).to_int() or -1
	}

	return true
}

// Applies the zip64 extra fields in `extra`; false when a needed value is missing.
fn apply_zip64(data Bytes, extra Span, var file ZipFile, need Zip64Need) Bool {
	var pos = extra.start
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

	return not left.compressed and not left.offset
}

type DirRead {
	status, next_pos Int
	file ZipFile
}

fn empty_zip_file() ZipFile {
	return ZipFile(
		name: Bytes([]), creator: 0, flags: 0, method: 0, crc32: 0, compressed_size: 0,
		size: 0, attrs: 0, offset: 0
	)
}

fn read_dir_header(data Bytes, pos, stop Int) DirRead {
	rem := stop - pos
	if rem <= 0 {
		return DirRead(status: DIR_EOF, next_pos: pos, file: empty_zip_file())
	}
	if rem < DIR_HEADER_LEN {
		return DirRead(status: DIR_SHORT, next_pos: stop, file: empty_zip_file())
	}
	if u32le_int(data, pos) != DIR_HEADER_SIG {
		return DirRead(status: DIR_FORMAT, next_pos: pos + 4, file: empty_zip_file())
	}

	name_len := u16le(data, pos + 28)
	extra_len := u16le(data, pos + 30)
	comment_len := u16le(data, pos + 32)
	total := name_len + extra_len + comment_len
	csize32 := u32le_int(data, pos + 20)
	size32 := u32le_int(data, pos + 24)
	off32 := u32le_int(data, pos + 42)
	var file = ZipFile(
		name: Bytes([]), creator: u16le(data, pos + 4), flags: u16le(data, pos + 8),
		method: u16le(data, pos + 10), crc32: u32le_u32(data, pos + 16),
		compressed_size: csize32.to_uint64() or 0, size: size32.to_uint64() or 0,
		attrs: u32le_u32(data, pos + 38), offset: off32
	)
	rest_pos := pos + DIR_HEADER_LEN
	rest_len := stop - rest_pos

	if rest_len < total {
		eof := rest_len == 0 and total > 0
		return DirRead(
			status: if eof { DIR_EOF } else { DIR_SHORT }, next_pos: stop, file: file
		)
	}

	file.name = data.view(rest_pos, rest_pos + name_len).clone()

	extra := Span(start: rest_pos + name_len, end: rest_pos + name_len + extra_len)
	need := Zip64Need(
		size: size32 == U32_MAX, compressed: csize32 == U32_MAX,
		offset: off32 == U32_MAX
	)
	ok_zip64 := apply_zip64(data, extra, file, need)
	return DirRead(
		status: if ok_zip64 { DIR_OK } else { DIR_FORMAT }, next_pos: rest_pos + total,
		file: file
	)
}

type EndRecord {
	records, size, offset UInt64
}

// True when the end record holds a value too large for it, which the zip64 end holds.
fn needs_zip64(end EndRecord) Bool {
	u16_max_u64 := 65535.to_uint64() or 0
	u32_max_u64 := 4294967295.to_uint64() or 0
	return (
		end.records == u16_max_u64 or end.size == u32_max_u64
		or end.offset == u32_max_u64
	)
}

fn is_zip64_locator(data Bytes, loc Int) Bool {
	if u32le_int(data, loc) != DIR64_LOC_SIG { return false }
	return u32le_int(data, loc + 4) == 0 and u32le_int(data, loc + 16) == 1
}

fn is_zip64_end(data Bytes, p Int) Bool {
	if p < 0 or p > data.length() or data.length() - p < DIR64_END_LEN { return false }
	return u32le_int(data, p) == DIR64_END_SIG
}

fn read_zip64_end(data Bytes, var end_offset Int, var end EndRecord) Bool {
	if not needs_zip64(end) { return true }

	loc := end_offset - DIR64_LOC_LEN
	if loc < 0 { return true }
	if loc + DIR64_LOC_LEN > data.length() { return false }
	if not is_zip64_locator(data, loc) { return true }

	p_u64 := u64le_u64(data, loc + 8)
	if p_u64 > i64_max_u64() { return false }

	p := p_u64.to_int() or -1
	end_offset = p
	if not is_zip64_end(data, p) { return false }

	end.records = u64le_u64(data, p + 32)
	end.size = u64le_u64(data, p + 40)
	end.offset = u64le_u64(data, p + 48)
	return true
}

fn directory_base(data Bytes, end_offset Int, end EndRecord) Int? {
	if end.size > i64_max_u64() or end.offset > i64_max_u64() { return null }

	end_size := end.size.to_int() or 0
	end_off := end.offset.to_int() or 0
	if end_size > end_offset { return null }

	at := end_offset - end_size
	if at >= data.length() { return null }

	var base = at - end_off

	if base > 0 and end_off <= data.length() {
		probe := read_dir_header(data, end_off, data.length())
		if probe.status == DIR_OK { base = 0 }
	}

	return base
}

// The counts of the end-of-directory record whose fields start at `b`.
fn end_record(data Bytes, b Int) EndRecord {
	return EndRecord(
		records: u16le(data, b + 6).to_uint64() or 0,
		size: u32le_int(data, b + 8).to_uint64() or 0,
		offset: u32le_int(data, b + 12).to_uint64() or 0
	)
}

// The members of the central directory at `start`, with offsets moved by `base`.
fn read_directory(data Bytes, start, base Int) List[ZipFile]! {
	var files List[ZipFile] = []
	var rd_pos = start

	while true {
		step := read_dir_header(data, rd_pos, data.length())
		rd_pos = step.next_pos
		if step.status == DIR_EOF { return error(invalid_data()) }
		if step.status != DIR_OK { break }

		var f = step.file
		f.offset = msrt_bits_wrapping_add(f.offset, base)
		files.append(f)
	}

	return ok(files)
}

export fn zip_open(data Bytes) List[ZipFile]! {
	end_at := find_end(data)
	if end_at == null { return error(invalid_data()) }

	var end = end_record(data, end_at + 4)
	var end_offset = end_at
	if not read_zip64_end(data, end_offset, end) { return error(invalid_data()) }

	base_opt := directory_base(data, end_offset, end)
	if base_opt == null { return error(invalid_data()) }

	base := base_opt
	start := msrt_bits_wrapping_add(base, end.offset.to_int() or 0)
	files := read_directory(data, start, base)?
	low_count := (files.length() % 65536).to_uint64() or 0
	if low_count != end.records % 65536 { return error(invalid_data()) }

	return ok(files)
}

fn mode_is_irregular(mode Int) Bool {
	return (
		mode == 24576 or mode == 8192 or mode == 4096 or mode == 40960 or mode == 49152
	)
}

// Whether the archive's creator system records Unix modes.
fn is_unix_creator(creator Int) Bool {
	return creator == CREATOR_UNIX or creator == CREATOR_MAC
}

export fn zip_kind(file ZipFile) ZipKind {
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
		is_dir = (file.attrs.to_int() & 16) != 0
	}

	directory := is_dir or is_dir_name(file)
	return ZipKind(regular: not directory and not irregular, directory: directory)
}

fn is_dir_name(file ZipFile) Bool {
	return (
		not file.name.is_empty()
		and file.name.get(file.name.length() - 1).to_int() == 47
	)
}

fn body_offset(file ZipFile, data Bytes) Int? {
	if (
		file.offset < 0 or file.offset > data.length()
		or data.length() - file.offset < FILE_HEADER_LEN
	) {
		return null
	}
	if u32le_int(data, file.offset) != FILE_HEADER_SIG { return null }

	return (
		file.offset + FILE_HEADER_LEN + u16le(data, file.offset + 26)
		+ u16le(data, file.offset + 28)
	)
}

export fn zip_check_open(file ZipFile, data Bytes) Bool {
	if body_offset(file, data) == null { return false }
	return is_dir_name(file) or file.method == 0 or file.method == 8
}

fn member_bytes(file ZipFile, move stored Bytes) Bytes! {
	if file.method == 0 {
		if (
			(stored.length().to_uint64() or 0) != file.compressed_size
			or file.compressed_size > file.size
		) {
			return error(invalid_data())
		}
		return ok(stored)
	}

	room := if file.size > i64_max_u64() { I64_MAX } else { file.size.to_int() or 0 }
	res := zlib_decompress(stored, COMPRESS_DEFLATE, room)
	if res.is_error() { return error(invalid_data()) }

	return res
}

// Checks the CRC a data descriptor after the member's `body` records.
fn descriptor_crc_ok(file ZipFile, data Bytes, body Int, sum UInt32) Bool {
	dlen_u64 := data.length().to_uint64() or 0
	if file.compressed_size > dlen_u64 { return false }

	csize := file.compressed_size.to_int() or 0
	if body > data.length() - csize { return false }

	at := body + csize
	avail := (data.length() - at).min(16)
	signed_desc := avail >= 4 and u32le_int(data, at) == DATA_DESC_SIG
	crc_at := if signed_desc { 4 } else { 0 }
	need := if signed_desc { 16 } else { 12 }
	return (
		avail >= need and u32le_u32(data, at + crc_at) == file.crc32
		and sum == file.crc32
	)
}

fn crc_ok(file ZipFile, data Bytes, body Int, sum UInt32) Bool {
	if (file.flags & 8) == 0 { return sum == file.crc32 }
	return descriptor_crc_ok(file, data, body, sum)
}

// The member's stored bytes, cut short at the end of the archive.
fn stored_bytes(file ZipFile, data Bytes, body Int) Bytes {
	avail_len := if body <= data.length() { data.length() - body } else { 0 }
	avail_u64 := avail_len.to_uint64() or 0
	stored_len := if file.compressed_size < avail_u64 {
		file.compressed_size.to_int() or 0
	} else {
		avail_len
	}
	if stored_len == 0 { return Bytes([]) }

	return data.view(body, body + stored_len).clone()
}

export fn zip_read(file ZipFile, data Bytes) Bytes! {
	body_opt := body_offset(file, data)
	if body_opt == null { return error(invalid_data()) }

	body := body_opt

	if is_dir_name(file) {
		if file.size != 0 { return error(invalid_data()) }
		return ok(Bytes([]))
	}

	stored := stored_bytes(file, data, body)
	content := member_bytes(file, stored)?
	if (content.length().to_uint64() or 0) != file.size { return error(invalid_data()) }
	if not crc_ok(file, data, body, crc32(content)) { return error(invalid_data()) }

	return ok(content)
}

// ---- writing ----

fn put16(var out BytesBuilder, v Int) Void {
	out.append((v & 255).to_uint8() or 0)
	out.append(((v >> 8) & 255).to_uint8() or 0)
}

fn put32_int(var out BytesBuilder, v Int) Void {
	put16(out, v & 65535)
	put16(out, (v >> 16) & 65535)
}

fn put32_u32(var out BytesBuilder, v UInt32) Void {
	out.append_uint32_le(v)
}

fn put64_int(var out BytesBuilder, v Int) Void {
	out.append_int64_le(v)
}

fn put_zeros(var out BytesBuilder, count Int) Void {
	for ignored in 0..count {
		out.append(0)
	}
}

fn put_extra(var out BytesBuilder) Void {
	put16(out, 21589)
	put16(out, 5)
	out.append(1)
	put32_int(out, UNIX_1980)
}

fn needs_utf8_flag(name Bytes) Bool {
	var at = 0
	n := name.length()

	while at < n {
		dec := decode_first(name, at)

		if item := dec {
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
	flags, method Int
	crc UInt32
	compressed_size, size, offset Int
	attrs UInt32
	zip64 Bool
}

fn member_body(m ZipMember, var body BytesBuilder) Int! {
	if m.directory { return ok(0) }

	if m.data.length() < STORE_LIMIT {
		body.append_bytes(m.data)
		return ok(0)
	}

	packed := zlib_compress(m.data, COMPRESS_DEFLATE, DEFLATE_LEVEL, null)?
	body.append_bytes(packed)
	return ok(8)
}

// Appends the data descriptor that follows a member's body.
fn put_descriptor(
	var out BytesBuilder, crc UInt32, compressed_size, size Int, zip64 Bool
) Void {
	put32_int(out, DATA_DESC_SIG)
	put32_u32(out, crc)

	if zip64 {
		put64_int(out, compressed_size)
		put64_int(out, size)
	} else {
		put32_int(out, compressed_size)
		put32_int(out, size)
	}
}

fn write_member(var out BytesBuilder, m ZipMember) ZipWriteRecord! {
	var body = BytesBuilder()
	var flags = if needs_utf8_flag(m.name) { 2048 } else { 0 }
	offset := out.length()
	method := member_body(m, body)?
	var crc UInt32 = 0
	var size = 0

	if not m.directory {
		flags += 8
		crc = crc32(m.data)
		size = m.data.length()
	}

	compressed_size := body.length()
	zip64 := compressed_size >= U32_MAX or size >= U32_MAX
	put32_int(out, FILE_HEADER_SIG)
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

	dir_attr := 1103101968.to_uint32() or 0
	file_attr := 2172649472.to_uint32() or 0
	attrs := if m.directory { dir_attr } else { file_attr }
	return ok(ZipWriteRecord(
		flags: flags, method: method, crc: crc, compressed_size: compressed_size,
		size: size, offset: offset, attrs: attrs, zip64: zip64
	))
}

fn write_dir_record(var out BytesBuilder, m ZipMember, r ZipWriteRecord) Void {
	big := r.zip64 or r.offset >= U32_MAX
	put32_int(out, DIR_HEADER_SIG)
	put16(out, 788)
	put16(out, if r.zip64 { 45 } else { 20 })
	put16(out, r.flags)
	put16(out, r.method)
	put16(out, 0)
	put16(out, DOS_DATE)
	put32_u32(out, r.crc)
	put32_int(out, if big { U32_MAX } else { r.compressed_size })
	put32_int(out, if big { U32_MAX } else { r.size })
	put16(out, m.name.length())
	put16(out, EXTRA_LENGTH + (if big { 28 } else { 0 }))
	put16(out, 0)
	put_zeros(out, 4)
	put32_u32(out, r.attrs)
	put32_int(out, if r.offset > U32_MAX { U32_MAX } else { r.offset })
	out.append_bytes(m.name)
	put_extra(out)

	if big {
		put16(out, 1)
		put16(out, 24)
		put64_int(out, r.size)
		put64_int(out, r.compressed_size)
		put64_int(out, r.offset)
	}
}

fn write_end(var out BytesBuilder, count, start, end_pos Int) Void {
	var records = count
	var size = end_pos - start
	var offset = start

	if records >= U16_MAX or size >= U32_MAX or offset >= U32_MAX {
		put32_int(out, DIR64_END_SIG)
		put64_int(out, DIR64_END_LEN - 12)
		put16(out, 45)
		put16(out, 45)
		put32_int(out, 0)
		put32_int(out, 0)
		put64_int(out, records)
		put64_int(out, records)
		put64_int(out, size)
		put64_int(out, offset)
		put32_int(out, DIR64_LOC_SIG)
		put32_int(out, 0)
		put64_int(out, end_pos)
		put32_int(out, 1)
		records = U16_MAX
		size = U32_MAX
		offset = U32_MAX
	}

	put32_int(out, DIR_END_SIG)
	put_zeros(out, 4)
	put16(out, records)
	put16(out, records)
	put32_int(out, size)
	put32_int(out, offset)
	put16(out, 0)
}

export fn zip_pack(var out BytesBuilder, members List[ZipMember]) Void! {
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

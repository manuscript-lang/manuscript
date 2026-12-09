// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	crc32 from "@std/data/checksum.ms",
	decode_first from "@std/data/utf8.ms",

	zlib_compress, zlib_decompress from "@std/internal/compress.ms",
	invalid_data from "@std/internal/errors.ms",
)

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
COMPRESS_DEFLATE := 2
DEFLATE_LEVEL := 5
STORE_LIMIT UInt := 64
DOS_DATE UInt := 33
UNIX_1980 UInt := 315532800
EXTRA_LENGTH UInt := 9
U16_MAX UInt := 65535
U32_MAX UInt := 4294967295
DIR_OK := 0
DIR_EOF := 1
DIR_SHORT := 2
DIR_FORMAT := 3

export type ZipFile {
	name Bytes
	creator, flags, method UInt
	crc32 UInt32
	compressed_size, size UInt64
	attrs UInt32
	offset UInt
}

export type ZipKind {
	regular, directory Bool
}

export type ZipMember {
	name, data Bytes
	directory Bool
}

fn u16le(data Bytes, at UInt) UInt {
	return data.uint16_le(at).get_or(0).to_uint64()
}

fn u32le(data Bytes, at UInt) UInt {
	return data.uint32_le(at).get_or(0).to_uint64()
}

fn u32le_u32(data Bytes, at UInt) UInt32 {
	return data.uint32_le(at).get_or(0)
}

fn u64le_u64(data Bytes, at UInt) UInt64 {
	return data.uint64_le(at).get_or(0)
}

fn find_end_in(data Bytes, window UInt) UInt? {
	size := data.length()
	len := size.min(window)
	base := size - len
	if len < DIR_END_LEN { return null }

	var at UInt = len - DIR_END_LEN + 1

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

fn find_end(data Bytes) UInt? {
	hit := find_end_in(data, 1024)
	if hit != null { return hit }
	if data.length() > 1024 { return find_end_in(data, 65 * 1024) }

	return null
}

fn apply_zip64(
	data Bytes, start, len UInt, var file ZipFile, need_s, need_cs, need_off Bool
) Bool {
	var pos UInt = start
	end := start + len
	var need_size = need_s
	var need_csize = need_cs
	var need_offset = need_off

	while end - pos >= 4 {
		tag := u16le(data, pos)
		field_len := u16le(data, pos + 2)
		pos += 4
		if end - pos < field_len { break }

		var fpos = pos
		fend := pos + field_len
		pos = fend

		if tag == 1 {
			if need_size {
				need_size = false
				if fend - fpos < 8 { return false }

				file.size = u64le_u64(data, fpos)
				fpos += 8
			}

			if need_csize {
				need_csize = false
				if fend - fpos < 8 { return false }

				file.compressed_size = u64le_u64(data, fpos)
				fpos += 8
			}

			if need_offset {
				need_offset = false
				if fend - fpos < 8 { return false }

				raw_off := u64le_u64(data, fpos)
				file.offset = raw_off
				fpos += 8
			}
		}
	}

	return not need_csize and not need_offset
}

type DirRead {
	status Int
	next_pos UInt
	file ZipFile
}

fn empty_zip_file() ZipFile {
	return ZipFile(
		name: Bytes([]), creator: 0, flags: 0, method: 0, crc32: 0, compressed_size: 0,
		size: 0, attrs: 0, offset: 0
	)
}

fn read_dir_header(data Bytes, pos, stop UInt) DirRead {
	if stop <= pos {
		return DirRead(status: DIR_EOF, next_pos: pos, file: empty_zip_file())
	}

	rem := stop - pos
	if rem < DIR_HEADER_LEN {
		return DirRead(status: DIR_SHORT, next_pos: stop, file: empty_zip_file())
	}
	if u32le(data, pos) != DIR_HEADER_SIG {
		return DirRead(status: DIR_FORMAT, next_pos: pos + 4, file: empty_zip_file())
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
		return DirRead(
			status: if eof { DIR_EOF } else { DIR_SHORT }, next_pos: stop, file: file
		)
	}

	file.name = data.view(rest_pos, rest_pos + name_len).clone()

	ok_zip64 := apply_zip64(
		data, rest_pos + name_len, extra_len, file, size32 == U32_MAX,
		csize32 == U32_MAX, off32 == U32_MAX
	)
	return DirRead(
		status: if ok_zip64 { DIR_OK } else { DIR_FORMAT }, next_pos: rest_pos + total,
		file: file
	)
}

type EndRecord {
	records, size, offset UInt64
}

fn read_zip64_end(data Bytes, var end_offset UInt, var end EndRecord) Bool {
	if end.records != U16_MAX and end.size != U32_MAX and end.offset != U32_MAX {
		return true
	}
	if end_offset < DIR64_LOC_LEN { return true }

	loc := end_offset - DIR64_LOC_LEN
	if loc + DIR64_LOC_LEN > data.length() { return false }
	if (
		u32le(data, loc) != DIR64_LOC_SIG or u32le(data, loc + 4) != 0
		or u32le(data, loc + 16) != 1
	) {
		return true
	}

	p := u64le_u64(data, loc + 8)
	if p > data.length() or data.length() - p < DIR64_END_LEN { return false }

	end_offset = p
	if u32le(data, p) != DIR64_END_SIG { return false }

	end.records = u64le_u64(data, p + 32)
	end.size = u64le_u64(data, p + 40)
	end.offset = u64le_u64(data, p + 48)
	return true
}

// The signed shift between the offsets the archive records and where its parts
// actually are, or null when the end record points outside `data`.
fn directory_base(data Bytes, end_offset UInt, end EndRecord) Int? {
	if end.size > end_offset { return null }

	at := end_offset - end.size
	if at >= data.length() { return null }

	var base = (at.to_int() or 0) - (end.offset.to_int() or 0)

	if base > 0 and end.offset <= data.length() {
		probe := read_dir_header(data, end.offset, data.length())
		if probe.status == DIR_OK { base = 0 }
	}

	return base
}

// An offset moved by the signed `base`; an offset moved below zero becomes the largest
// word, which no read accepts.
fn shifted(offset UInt, base Int) UInt {
	if base >= 0 { return offset + (base.to_uint64() or 0) }

	back := (0 - base).to_uint64() or 0
	if offset < back { return 18446744073709551615 }

	return offset - back
}

export fn zip_open(data Bytes) List[ZipFile]! {
	end_at := find_end(data)
	if end_at == null { return error(invalid_data()) }

	b := end_at + 4
	var end = EndRecord(
		records: u16le(data, b + 6), size: u32le(data, b + 8),
		offset: u32le(data, b + 12)
	)
	var end_offset = end_at
	if not read_zip64_end(data, end_offset, end) { return error(invalid_data()) }

	base_opt := directory_base(data, end_offset, end)
	if base_opt == null { return error(invalid_data()) }

	base := base_opt
	start := shifted(end.offset, base)
	var files List[ZipFile] = []
	var rd_pos UInt = start
	stop := data.length()

	while true {
		step := read_dir_header(data, rd_pos, stop)
		rd_pos = step.next_pos
		if step.status == DIR_EOF { return error(invalid_data()) }
		if step.status != DIR_OK { break }

		var f = step.file
		f.offset = shifted(f.offset, base)
		files.append(f)
	}

	low_count := files.length() % 65536
	low_rec := end.records % 65536
	if low_count != low_rec { return error(invalid_data()) }

	return ok(files)
}

export fn zip_kind(file ZipFile) ZipKind {
	var is_dir = false
	var irregular = false
	creator := file.creator / 256

	if creator == CREATOR_UNIX or creator == CREATOR_MAC {
		mode_masked := (file.attrs.to_int() >> 16) & 61440

		if (
			mode_masked == 24576 or mode_masked == 8192 or mode_masked == 4096
			or mode_masked == 40960 or mode_masked == 49152
		) {
			irregular = true
		} else if mode_masked == 16384 {
			is_dir = true
		}
	} else if (
		creator == CREATOR_NTFS or creator == CREATOR_VFAT or creator == CREATOR_FAT
	) {
		is_dir = (file.attrs.to_int() & 16) != 0
	}

	if not file.name.is_empty() and file.name.get(
		file.name.length() - 1
	).to_int() == 47 {
		is_dir = true
	}
	return ZipKind(regular: not is_dir and not irregular, directory: is_dir)
}

fn is_dir_name(file ZipFile) Bool {
	return (
		not file.name.is_empty()
		and file.name.get(file.name.length() - 1).to_int() == 47
	)
}

fn body_offset(file ZipFile, data Bytes) UInt? {
	if (file.offset > data.length() or data.length() - file.offset < FILE_HEADER_LEN) {
		return null
	}
	if u32le(data, file.offset) != FILE_HEADER_SIG { return null }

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
		if (stored.length() != file.compressed_size or file.compressed_size > file.size) {
			return error(invalid_data())
		}
		return ok(stored)
	}

	res := zlib_decompress(stored, COMPRESS_DEFLATE, file.size)
	if res.is_error() { return error(invalid_data()) }

	return res
}

fn crc_ok(file ZipFile, data Bytes, body UInt, sum UInt32) Bool {
	if (file.flags & 8) == 0 {
		return sum == file.crc32
	}

	csize := file.compressed_size
	if csize > data.length() or body > data.length() - csize { return false }

	at := body + csize
	rem := data.length() - at
	avail := rem.min(16)
	signed_desc := avail >= 4 and u32le(data, at) == DATA_DESC_SIG
	var crc_at UInt = 0
	var need UInt = 12

	if signed_desc {
		crc_at = 4
		need = 16
	}

	return (
		avail >= need and u32le_u32(data, at + crc_at) == file.crc32
		and sum == file.crc32
	)
}

export fn zip_read(file ZipFile, data Bytes) Bytes! {
	body_opt := body_offset(file, data)
	if body_opt == null { return error(invalid_data()) }

	body := body_opt

	if is_dir_name(file) {
		if file.size != 0 { return error(invalid_data()) }
		return ok(Bytes([]))
	}

	var avail_len UInt = 0
	if body <= data.length() { avail_len = data.length() - body }

	stored_len := file.compressed_size.min(avail_len)
	var stored = Bytes([])
	if stored_len != 0 { stored = data.view(body, body + stored_len).clone() }

	content := member_bytes(file, stored)?
	if content.length() != file.size { return error(invalid_data()) }
	if not crc_ok(file, data, body, crc32(content)) { return error(invalid_data()) }

	return ok(content)
}

// ---- writing ----

fn put16(var out BytesBuilder, v UInt) Void {
	out.append((v & 255).to_uint8() or 0)
	out.append(((v >> 8) & 255).to_uint8() or 0)
}

fn put32(var out BytesBuilder, v UInt) Void {
	put16(out, v & 65535)
	put16(out, (v >> 16) & 65535)
}

fn put32_u32(var out BytesBuilder, v UInt32) Void {
	out.append_uint32_le(v)
}

fn put64(var out BytesBuilder, v UInt) Void {
	out.append_uint64_le(v)
}

fn put_zeros(var out BytesBuilder, count UInt) Void {
	for ignored in 0..count {
		out.append(0)
	}
}

fn put_extra(var out BytesBuilder) Void {
	put16(out, 21589)
	put16(out, 5)
	out.append(1)
	put32(out, UNIX_1980)
}

fn needs_utf8_flag(name Bytes) Bool {
	var at UInt = 0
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
	flags, method UInt
	crc UInt32
	compressed_size, size, offset UInt
	attrs UInt32
	zip64 Bool
}

fn member_body(m ZipMember, var body BytesBuilder) UInt! {
	if m.directory { return ok(0) }

	if m.data.length() < STORE_LIMIT {
		body.append_bytes(m.data)
		return ok(0)
	}

	packed := zlib_compress(m.data, COMPRESS_DEFLATE, DEFLATE_LEVEL, null)?
	body.append_bytes(packed)
	return ok(8)
}

fn write_member(var out BytesBuilder, m ZipMember) ZipWriteRecord! {
	var body = BytesBuilder()
	var flags UInt = 0
	if needs_utf8_flag(m.name) { flags = 2048 }

	offset := out.length()
	method := member_body(m, body)?
	var crc UInt32 = 0
	var size UInt = 0

	if not m.directory {
		flags += 8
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

	if not m.directory {
		put32(out, DATA_DESC_SIG)
		put32_u32(out, crc)

		if zip64 {
			put64(out, compressed_size)
			put64(out, size)
		} else {
			put32(out, compressed_size)
			put32(out, size)
		}
	}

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
	put32(out, DIR_HEADER_SIG)
	put16(out, 788)
	put16(out, if r.zip64 { 45 } else { 20 })
	put16(out, r.flags)
	put16(out, r.method)
	put16(out, 0)
	put16(out, DOS_DATE)
	put32_u32(out, r.crc)
	put32(out, if big { U32_MAX } else { r.compressed_size })
	put32(out, if big { U32_MAX } else { r.size })
	put16(out, m.name.length())

	var extra_len = EXTRA_LENGTH
	if big { extra_len += 28 }
	put16(out, extra_len)
	put16(out, 0)
	put_zeros(out, 4)
	put32_u32(out, r.attrs)
	put32(out, if r.offset > U32_MAX { U32_MAX } else { r.offset })
	out.append_bytes(m.name)
	put_extra(out)

	if big {
		put16(out, 1)
		put16(out, 24)
		put64(out, r.size)
		put64(out, r.compressed_size)
		put64(out, r.offset)
	}
}

fn write_end(var out BytesBuilder, count, start, end_pos UInt) Void {
	var records = count
	var size = end_pos - start
	var offset = start

	if records >= U16_MAX or size >= U32_MAX or offset >= U32_MAX {
		put32(out, DIR64_END_SIG)
		put64(out, DIR64_END_LEN - 12)
		put16(out, 45)
		put16(out, 45)
		put32(out, 0)
		put32(out, 0)
		put64(out, records)
		put64(out, records)
		put64(out, size)
		put64(out, offset)
		put32(out, DIR64_LOC_SIG)
		put32(out, 0)
		put64(out, end_pos)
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

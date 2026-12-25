// ms: allow_effect ffi

import (
	Bytes, BytesBuilder from "@std/bytes.ms",
	is_valid from "@std/data/utf8.ms",
	ReadStream, through from "@std/io/io.ms",

	ZLIB_DEFLATE, ZLIB_GZIP, ZLIB_ZLIB from "@std/internal/abi/types.ms",
	ZlibDecoder, ZlibEncoder, zlib_compress, zlib_decoder_inactive, zlib_decoder_new,
	zlib_decompress, zlib_encoder_inactive,
	zlib_encoder_new from "@std/internal/archive/compress.ms",
	MAX_SPECIAL, TarItem, TarType, is_extension_header, is_header_only, is_zero_block,
	tar_header_size, tar_next, tar_pax_size, tar_reader_new,
	tar_type from "@std/internal/archive/tar.ms",
	tar_finish, tar_write_entry from "@std/internal/archive/tar_write.ms",
	ZipFile, ZipKind, ZipMember, zip_check_open, zip_kind, zip_open, zip_pack,
	zip_read from "@std/internal/archive/zip.ms",
	invalid_data, invalid_input, limit_exceeded, unsupported,
	within from "@std/internal/runtime/errors.ms",
)

// One file or directory in an archive. Paths use forward slashes.
export type ArchiveEntry {
	// Relative forward-slash path. `pack` and `unpack` reject path traversal, absolute
	// paths and duplicate normalized names. Tar `unpack` also skips a bare `./` entry
	// and strips a leading `./` from member names (as in `tar -cf x.tar .`); `pack` is
	// strict. `unpack` returns directory paths without a trailing slash.
	path String
	// File contents as immutable bytes; a directory entry must have empty bytes.
	data Bytes
	// True for a directory entry, false for a regular file. Links and special files
	// are not supported.
	directory Bool
}

// Limits applied while unpacking untrusted archive data. A field left as `null` sets
// no limit.
export type ArchiveOptions {
	// Maximum unpacked entries, including directories.
	max_entries UInt?
	// Maximum unpacked bytes for each entry; zero admits only empty data.
	max_entry_bytes UInt?
	// Maximum unpacked file bytes summed across all entries.
	max_bytes UInt?
}

// A supported archive format.
export enum ArchiveFormat {
	Zip  // ZIP files and directories.
	Tar  // TAR files and directories.
}

// Encodes `entries` as `format`. When `max_bytes` is supplied, it bounds the encoded
// output.
export fn pack(
	entries &List[ArchiveEntry], format ArchiveFormat, max_bytes UInt?
) Bytes! {
	return archive_pack(entries, format, max_bytes)
}

// Decodes archive `data` in `format`, applying the entry and size limits in
// `options`.
export fn unpack(
	data &Bytes, format ArchiveFormat, options &ArchiveOptions = ArchiveOptions()
) List[ArchiveEntry]! {
	return archive_unpack(
		data, format, options.max_entries, options.max_entry_bytes, options.max_bytes
	)
}

// A compression format. `Deflate` is raw DEFLATE without a wrapper.
export enum CompressionFormat {
	Gzip  // DEFLATE data wrapped in GZIP headers and a checksum trailer.
	Zlib  // DEFLATE data with ZLIB header and Adler-32 checksum framing.
	Deflate  // Raw DEFLATE without framing.
}

fn compression_format_code(format CompressionFormat) Int {
	return match format {
		Gzip => ZLIB_GZIP
		Zlib => ZLIB_ZLIB
		Deflate => ZLIB_DEFLATE
	}
}

// Settings for `compress`: the DEFLATE level (0 to 9, default 6) and an optional limit
// on the encoded output bytes.
export type CompressOptions {
	// Compression level 0 to 9, where 0 stores the data uncompressed and 6 is balanced.
	// Other levels return `EINVAL`.
	level Int = 6
	// Maximum encoded bytes; `null` sets no limit.
	max_bytes UInt?
}

// Compresses `data` as `format`. When `options.max_bytes` is supplied, it bounds the
// encoded output.
export fn compress(
	data &Bytes, format CompressionFormat, options &CompressOptions = CompressOptions()
) Bytes! {
	return zlib_compress(
		data, compression_format_code(format), options.level, options.max_bytes
	)
}

// Decompresses `data` from `format`. Output beyond `max_bytes` stops with
// `EOVERFLOW`.
export fn decompress(data &Bytes, format CompressionFormat, max_bytes UInt?) Bytes! {
	return zlib_decompress(data, compression_format_code(format), max_bytes)
}

type CompressingSource {
	input ReadStream[Bytes]
	encoder ZlibEncoder
	finished Bool
	failure Error?
}

fn var CompressingSource.next() Bytes?! {
	if self.finished { return ok(null) }

	failure := self.failure
	if failure != null { return error(failure.clone()) }

	while true {
		step := self.input.next()?
		chunk := step

		if chunk != null {
			packed := self.encoder.push(chunk)
			if not packed.is_empty() { return ok(packed) }
		} else {
			self.finished = true

			tail := self.encoder.end()
			self.encoder = zlib_encoder_inactive()
			if not tail.is_empty() { return ok(tail) }

			return ok(null)
		}
	}
}

fn move CompressingSource.close() Void! {
	return self.input.close()
}

// Compresses a byte stream into `format`, chunk by chunk, holding only the codec's
// window in memory. `level` defaults to 6 and must be 0 to 9; otherwise reads fail
// with `EINVAL`. Closing the result closes `input`.
export fn compressed(
	input ReadStream[Bytes], format CompressionFormat, level Int = 6
) ReadStream[Bytes] {
	made := zlib_encoder_new(compression_format_code(format), level)
	var cause Error? = if made.is_error() { made.err().clone() } else { null }
	if encoder := made {
		return ReadStream[Bytes](CompressingSource(
			input: input, encoder: encoder, finished: false, failure: null
		))
	}

	return ReadStream[Bytes](CompressingSource(
		input: input, encoder: zlib_encoder_inactive(), finished: false, failure: cause
	))
}

type DecompressingSource {
	input ReadStream[Bytes]
	decoder ZlibDecoder
	finished Bool
	failure Error?
}

// Releases the decoder and leaves an inactive one behind.
fn var DecompressingSource.retire() Void {
	self.decoder = zlib_decoder_inactive()
}

// Records `err` as the failure every later read repeats; returns it.
fn var DecompressingSource.fail(err Error) Error {
	self.failure = err.clone()
	return err
}

// Decodes `chunk`: the plain bytes it completes, possibly none.
fn var DecompressingSource.inflate(chunk &Bytes) Bytes! {
	res := self.decoder.push(chunk)

	if res.is_error() {
		err := self.fail(res.into_err())
		self.retire()
		return error(err)
	}

	return ok(res.get_or(Bytes()))
}

// Ends the stream: the last plain bytes, or the error a truncated or trailing stream
// raises.
fn var DecompressingSource.finish() Bytes! {
	res := self.decoder.end()
	self.retire()
	if res.is_error() { return error(self.fail(res.into_err())) }

	self.finished = true
	return ok(res.get_or(Bytes()))
}

fn var DecompressingSource.next() Bytes?! {
	if self.finished { return ok(null) }

	failure := self.failure
	if failure != null { return error(failure.clone()) }

	while true {
		chunk := self.input.next()?

		if chunk == null {
			last := self.finish()?
			if last.is_empty() { return ok(null) }

			return ok(last)
		}

		plain := self.inflate(chunk)?
		if not plain.is_empty() { return ok(plain) }
	}
}

fn move DecompressingSource.close() Void! {
	return self.input.close()
}

// Decompresses a byte stream from `format`, chunk by chunk. Malformed or truncated
// data, or bytes after the payload, fail the read with `EBADMSG`. `max_bytes` bounds
// the total output, and exceeding it fails with `EOVERFLOW`. Closing the result closes
// `input`.
export fn decompressed(
	input ReadStream[Bytes], format CompressionFormat, max_bytes UInt?
) ReadStream[Bytes] {
	made := zlib_decoder_new(compression_format_code(format), max_bytes)
	var cause Error? = if made.is_error() { made.err().clone() } else { null }
	if decoder := made {
		return ReadStream[Bytes](DecompressingSource(
			input: input, decoder: decoder, finished: false, failure: null
		))
	}

	return ReadStream[Bytes](DecompressingSource(
		input: input, decoder: zlib_decoder_inactive(), finished: false, failure: cause
	))
}

// The size from which a header's member is not a real one.
MAX_MEMBER_BYTES UInt := 4503599627370496

// A tar header as framing needs it: its kind and data size, and the padded bytes of
// data that follow.
type TarHeader {
	kind TarType
	size, padded UInt
}

// Frames a tar byte stream into members (extension headers, the header and
// its data) and unpacks each one with `unpack`, so only one entry is in memory at a
// time.
type TarEntries {
	options ArchiveOptions
	buffer BytesBuilder
	offset, count, total UInt
	done Bool
	end Bytes
	// Cleaned paths seen so far, the file paths among them, and every ancestor
	// directory of a seen path.
	names Set[String]
	files Set[String]
	parents Set[String]
}

fn var TarEntries.step(value Bytes, var out &List[ArchiveEntry]) Void! {
	if self.done { return ok() }

	self.buffer.append_bytes(value)
	return drain_tar(self, out, false)
}

fn var TarEntries.finish(var out &List[ArchiveEntry]) Void! {
	if self.done { return ok() }

	drain_tar(self, out, true)?
	if self.done or tar_avail(self) == 0 { return ok() }

	return error(Error("truncated tar", kind: "EBADMSG"))
}

fn tar_avail(tar &TarEntries) UInt {
	return tar.buffer.length() - tar.offset
}

fn tar_compact(var tar &TarEntries) Void {
	if tar.offset == 0 { return }

	if tar.offset >= tar.buffer.length() {
		tar.buffer.clear()
		tar.offset = 0
		return
	}

	if tar.offset >= 65536 and tar.offset * 2 >= tar.buffer.length() {
		tail := tar.buffer.view(tar.offset, tar.buffer.length()).clone()
		tar.buffer.clear()
		tar.buffer.append_bytes(tail)
		tar.offset = 0
	}
}

fn check_member_size(tar &TarEntries, size UInt) Void! {
	if not within(size, tar.options.max_entry_bytes) {
		return error(limit_exceeded())
	}
	if not within(tar.total + size, tar.options.max_bytes) {
		return error(limit_exceeded())
	}
}

// Fails when the members unpacked so far are over `max_entries` or `max_bytes`.
fn check_tar_totals(tar &TarEntries) Void! {
	if not within(tar.count, tar.options.max_entries) {
		return error(limit_exceeded())
	}
	if not within(tar.total, tar.options.max_bytes) {
		return error(limit_exceeded())
	}
}

fn valid_tar_header_size(extension Bool, declared, size UInt) Bool {
	if extension and declared > MAX_SPECIAL { return false }
	return declared < MAX_MEMBER_BYTES and size < MAX_MEMBER_BYTES
}

// The header block at `at`, with `override` (a PAX size, or null) applied to a real
// member.
fn read_tar_header(tar &TarEntries, at UInt, override UInt?) TarHeader! {
	pos := tar.offset + at
	block := tar.buffer.view(pos, pos + 512)
	kind := tar_type(block.get_or(156, 0).to_int())
	declared := tar_header_size(block)?
	extension := is_extension_header(kind)
	var size = declared
	if not extension and override != null { size = override }
	if not valid_tar_header_size(extension, declared, size) {
		return error(Error("invalid archive", kind: "EBADMSG"))
	}

	var padded = (size + 511) / 512 * 512

	// Refuse a member that is over a limit from its header, before any of its data is
	// buffered.
	if not extension and padded > 0 { check_member_size(tar, size)? }
	if is_header_only(kind) { padded = 0 }
	return ok(TarHeader(kind, size, padded))
}

// The length of a final member the input ended inside: whole when its data is complete
// but its padding is short, as `unpack` accepts it; otherwise 0.
fn short_tar_member(tar &TarEntries, head &TarHeader, at UInt, ended Bool) UInt {
	var slack UInt = 0
	if head.padded > 0 { slack = head.padded - head.size }

	avail := tar_avail(tar)
	if ended and not is_extension_header(head.kind) and avail >= at - slack {
		return avail
	}

	return 0
}

fn tar_pax_override(tar &TarEntries, head &TarHeader, at UInt, current UInt?) UInt?! {
	if head.kind != TarType.PaxHeader { return ok(current) }

	start := tar.offset + at - head.padded
	found := tar_pax_size(tar.buffer.view(start, start + head.size))?
	if found != null { return ok(found) }

	return ok(current)
}

// The byte length of the member at the start of the buffer, or 0 while its
// end has not arrived. Once the input has ended (`ended`), a final member whose data is
// complete but whose padding is short counts as whole, as `unpack` accepts it.
fn tar_member_length(tar &TarEntries, ended Bool) UInt! {
	var at UInt = 0
	avail := tar_avail(tar)

	// A PAX `size` record replaces the size field of the header that follows it.
	var override UInt? = null

	while true {
		if avail < at + 512 { return ok(0) }

		head := read_tar_header(tar, at, override)?
		at += 512 + head.padded
		if is_extension_header(head.kind) and at > MAX_SPECIAL {
			return error(Error("invalid archive", kind: "EBADMSG"))
		}
		if avail < at { return ok(short_tar_member(tar, head, at, ended)) }
		if not is_extension_header(head.kind) { return ok(at) }

		override = tar_pax_override(tar, head, at, override)?
	}
}

fn admit_tar_entry(var tar &TarEntries, path &String, directory Bool) Void! {
	invalid Void! := error(Error("invalid archive", kind: "EBADMSG"))
	if tar.names.contains(path) { return invalid }
	if not directory and tar.parents.contains(path) { return invalid }

	var dir = path.clone()

	while true {
		slash := dir.last_index_of("/")
		if slash == null { break }

		dir = dir.view(0, slash).clone()
		if tar.files.contains(dir) { return invalid }

		tar.parents.add(dir.clone())
	}

	if not directory { tar.files.add(path.clone()) }
	tar.names.add(path.clone())
}

// Splits the first `length` bytes off the buffer and unpacks them as one member into
// `out`.
fn take_tar_member(
	var tar &TarEntries, length UInt, var out &List[ArchiveEntry]
) Void! {
	short := length % 512
	pad UInt := if short != 0 { 512 - short } else { 0 }
	var assembled = BytesBuilder()
	assembled.reserve(length + pad + tar.end.length())
	assembled.append_bytes(tar.buffer.view(tar.offset, tar.offset + length))
	if pad != 0 { assembled.append_bytes(tar.end.view(0, pad)) }
	assembled.append_bytes(tar.end)
	tar.offset += length
	tar_compact(tar)

	for entry in unpack(assembled.build(), ArchiveFormat.Tar, tar.options)? {
		admit_tar_entry(tar, entry.path, entry.directory)?
		tar.count += 1
		tar.total += entry.data.length()
		out.append(entry)
	}

	check_tar_totals(tar)?
}

fn drain_tar(var tar &TarEntries, var out &List[ArchiveEntry], ended Bool) Void! {
	while true {
		if (
			tar_avail(tar) >= 512
			and is_zero_block(tar.buffer.view(tar.offset, tar.offset + 512), 0)
		) {
			tar.done = true
			tar.buffer.clear()
			tar.offset = 0
			return ok(void)
		}

		length := tar_member_length(tar, ended)?
		if length == 0 { return ok(void) }

		take_tar_member(tar, length, out)?
	}
}

// Reads the entries of a tar byte stream one at a time, for archives too big to hold
// in memory. Each entry is validated as `unpack` does. `max_entry_bytes` bounds one
// entry, and `max_entries` and `max_bytes` bound the whole archive; exceeding a limit
// fails the read with `EOVERFLOW`. A truncated archive fails with `EBADMSG`.
//
// Like `unpack`, it stops at the first zero block and ignores what follows, since
// archives are often padded to a blocking factor. It accepts a last member whose data
// is complete but whose padding is short. Unlike a compression stream, a tar has no
// trailer to check. Closing the result closes `input`.
export fn tar_entries(
	input ReadStream[Bytes], options &ArchiveOptions = ArchiveOptions()
) ReadStream[ArchiveEntry] {
	end_zeros List[UInt8] := [0].repeated(1024)
	return through[Bytes, ArchiveEntry](
		input,
		TarEntries(
			options: options.clone(), buffer: BytesBuilder(), offset: 0, count: 0,
			total: 0, done: false, end: Bytes(end_zeros), names: Set[String](),
			files: Set[String](), parents: Set[String]()
		),
	)
}

fn has_bad_path_bytes(raw &Bytes) Bool {
	for i in 0..raw.length() {
		b := raw.get(i).to_int()
		if b == 92 or b == 58 or b == 0 { return true }
	}

	return false
}

fn components_valid(raw &Bytes, len UInt) Bool {
	var start UInt = 0

	for i in 0..(len + 1) {
		if i < len and raw.get(i) != b'/' { continue }

		part_len := i - start
		if part_len == 0 { return false }
		if part_len == 1 and raw.get(start) == b'.' { return false }
		if (part_len == 2 and raw.get(start) == b'.' and raw.get(start + 1) == b'.') {
			return false
		}

		start = i + 1
	}

	return true
}

fn path_valid(raw &Bytes, directory Bool) Bool {
	n := raw.length()
	if (n == 0 or not is_valid(raw) or has_bad_path_bytes(raw) or raw.get(0) == b'/') {
		return false
	}

	slash := raw.get(n - 1) == b'/'
	var check_len UInt = n

	if directory {
		if slash { check_len = n - 1 }
	} else if slash {
		return false
	}

	return components_valid(raw, check_len)
}

fn clean_path_bytes(raw &Bytes, directory Bool) Bytes {
	n := raw.length()
	if directory and n > 0 and raw.get(n - 1) == b'/' {
		return raw.view(0, n - 1).clone()
	}

	return raw.clone()
}

fn clean_path_string(raw &Bytes, directory Bool) String? {
	cleaned := clean_path_bytes(raw, directory)
	return cleaned.decode_utf8()
}

fn strip_dot_slash(raw &Bytes) Bytes {
	var at UInt = 0
	n := raw.length()
	while at + 1 < n and raw.get(at) == b'.' and raw.get(at + 1) == b'/' {
		at += 2
	}
	if at == 0 { return raw.clone() }

	return raw.view(at, n).clone()
}

fn is_dot_bytes(raw &Bytes) Bool {
	return raw.length() == 1 and raw.get(0) == b'.'
}

type ArchiveNames {
	kinds Map[String, Bool]
}

fn var ArchiveNames.add(key &String, directory Bool) Bool {
	if self.kinds.contains(key) { return false }

	self.kinds.add(key.clone(), directory)
	return true
}

// Whether a proper prefix of `key` before a slash names a file, not a directory.
fn ArchiveNames.under_file(key &String) Bool {
	kbytes := key.view_bytes()

	for i in 0..kbytes.length() {
		if kbytes.get(i) != b'/' { continue }

		dir_val := self.kinds.get(key.view(0, i))
		if dir_val != null and not dir_val { return true }
	}

	return false
}

fn ArchiveNames.has_conflict() Bool {
	return self.kinds.keys().any(key => self.under_file(key))
}

// The name of `entry` as stored: the cleaned path, with a trailing slash on
// directories.
fn member_name(entry &ArchiveEntry) Bytes {
	cbytes := clean_path_bytes(entry.path.view_bytes(), entry.directory)
	var arch = BytesBuilder()
	arch.reserve(cbytes.length() + 1)
	arch.append_bytes(cbytes)
	if entry.directory { arch.append(b'/') }
	return arch.build()
}

// Checks every entry's path and rejects duplicates and files used as directories.
fn pack_check(entries &List[ArchiveEntry]) Void! {
	var names = ArchiveNames(kinds: Map[String, Bool]())

	for entry in entries {
		raw := entry.path.view_bytes()
		dir := entry.directory
		if not path_valid(raw, dir) or (dir and not entry.data.is_empty()) {
			return error(invalid_input())
		}

		cleaned := clean_path_string(raw, dir)
		if cleaned == null { return error(invalid_input()) }
		if not names.add(cleaned, dir) { return error(invalid_data()) }
	}

	if names.has_conflict() { return error(invalid_data()) }
}

fn pack_zip(var out &BytesBuilder, entries &List[ArchiveEntry]) Void! {
	var members = List[ZipMember](reserve: entries.length())
	var too_long = false

	for entry in entries {
		mname := member_name(entry)
		if mname.length() > 65535 { too_long = true }
		members.append(
			ZipMember(
				name: mname, data: entry.data.clone(), directory: entry.directory
			)
		)
	}

	if too_long { return error(invalid_input()) }

	zip_pack(out, members)?
}

fn pack_tar(var out &BytesBuilder, entries &List[ArchiveEntry], max_bytes UInt?) Void! {
	for entry in entries {
		if not tar_write_entry(out, member_name(entry), entry.data, entry.directory) {
			return error(limit_exceeded())
		}
		if not within(out.length(), max_bytes) { return error(limit_exceeded()) }
	}

	tar_finish(out)
}

fn archive_pack(
	entries &List[ArchiveEntry], format ArchiveFormat, max_bytes UInt?
) Bytes! {
	pack_check(entries)?

	var out = BytesBuilder()

	if format == ArchiveFormat.Zip {
		pack_zip(out, entries)?
	} else {
		pack_tar(out, entries, max_bytes)?
	}

	packed := out.build()
	if not within(packed.length(), max_bytes) { return error(limit_exceeded()) }

	return ok(packed)
}

// The caller's caps on an unpack: entries, bytes per entry, and the bytes still allowed
// in total.
type ArchiveLimits {
	max_entries, max_entry, remaining UInt?
}

// Whether `size` is over the per-entry or the remaining total cap.
fn ArchiveLimits.exceeds(size UInt) Bool {
	return not within(size, self.max_entry) or not within(size, self.remaining)
}

fn var ArchiveLimits.spend(size UInt) Void {
	left := self.remaining
	if left != null { self.remaining = left - size }
}

// The entries read so far, the names they claimed and what is left of the caps.
type Unpacked {
	names ArchiveNames
	entries List[ArchiveEntry]
	limits ArchiveLimits
}

// Validates and claims the name of the next entry; returns its cleaned path.
fn var Unpacked.claim(raw &Bytes, directory Bool) String! {
	if not path_valid(raw, directory) { return error(invalid_data()) }

	cleaned := clean_path_string(raw, directory)
	if cleaned == null { return error(invalid_data()) }
	if not self.names.add(cleaned, directory) { return error(invalid_data()) }

	cap := self.limits.max_entries
	if cap != null and self.entries.length() >= cap { return error(limit_exceeded()) }

	return ok(cleaned)
}

fn var Unpacked.push(path String, body Bytes, directory Bool) Void {
	self.entries.append(ArchiveEntry(path: path, data: body, directory: directory))
}

// Rejects a member over the caps, cut short, or a directory with content.
fn Unpacked.check_tar_sizes(item &TarItem, directory Bool) Void! {
	if self.limits.exceeds(item.size) { return error(limit_exceeded()) }
	if item.truncated { return error(invalid_data()) }
	if self.limits.exceeds(item.length) { return error(limit_exceeded()) }
	if directory and item.length != 0 { return error(invalid_data()) }
}

// Adds the tar member `item`; `.` directories are skipped.
fn var Unpacked.add_tar(data &Bytes, item &TarItem) Void! {
	directory := item.kind == TarType.Dir
	if not (
		directory or item.kind == TarType.Regular or item.kind == TarType.OldRegular
	) {
		return error(unsupported())
	}

	name := strip_dot_slash(item.name)
	if directory and (name.is_empty() or is_dot_bytes(name)) { return ok(void) }

	cleaned := self.claim(name, directory)?
	self.check_tar_sizes(item, directory)?
	self.limits.spend(item.length)

	body := if item.length == 0 {
		Bytes([])
	} else {
		data.view(item.start, item.start + item.length).clone()
	}
	self.push(cleaned, body, directory)
}

// Adds the zip member `file`.
fn var Unpacked.add_zip(data &Bytes, file &ZipFile) Void! {
	kind := zip_kind(file)
	if not is_valid(file.name) or kind == ZipKind.Irregular {
		return error(unsupported())
	}
	if self.limits.exceeds(file.size) { return error(limit_exceeded()) }
	if not zip_check_open(file, data) { return error(invalid_data()) }

	cleaned := self.claim(file.name, kind == ZipKind.Directory)?
	body := zip_read(file, data)?
	if self.limits.exceeds(body.length()) { return error(limit_exceeded()) }
	if kind == ZipKind.Directory and not body.is_empty() {
		return error(invalid_data())
	}

	self.limits.spend(body.length())
	self.push(cleaned, body, kind == ZipKind.Directory)
}

fn var Unpacked.read_tar(data &Bytes) Void! {
	var reader = tar_reader_new()

	while true {
		next := tar_next(data, reader)?
		if next == null { return ok(void) }

		self.add_tar(data, next)?
	}
}

fn var Unpacked.read_zip(data &Bytes) Void! {
	files := zip_open(data)?
	cap := self.limits.max_entries
	if cap != null and files.length() > cap { return error(limit_exceeded()) }

	for file in files {
		self.add_zip(data, file)?
	}
}

// The entries, unless a file is also used as a directory.
fn move Unpacked.finish() List[ArchiveEntry]! {
	if self.names.has_conflict() { return error(invalid_data()) }
	return ok(self.entries)
}

fn archive_unpack(
	data &Bytes, format ArchiveFormat, max_entries, max_entry_bytes,
	max_total_bytes UInt?
) List[ArchiveEntry]! {
	limits := ArchiveLimits(
		max_entries: max_entries, max_entry: max_entry_bytes, remaining: max_total_bytes
	)
	var state = Unpacked(
		names: ArchiveNames(kinds: Map[String, Bool]()), entries: [], limits: limits
	)

	if format == ArchiveFormat.Tar {
		state.read_tar(data)?
	} else {
		state.read_zip(data)?
	}

	return state.finish()
}

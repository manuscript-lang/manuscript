// ms: allow_effect std.clock.read
// ms: allow_effect ffi

import (
	Bytes, BytesBuilder, join from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",

	ZLIB_DEFLATE, ZLIB_GZIP, ZLIB_ZLIB from "@std/internal/abi/types.ms",
	archive_pack, archive_unpack from "@std/internal/archive/archive.ms",
	ZlibDecoder, ZlibEncoder, zlib_compress, zlib_decoder_inactive, zlib_decoder_new,
	zlib_decompress, zlib_encoder_inactive,
	zlib_encoder_new from "@std/internal/archive/compress.ms",
	limit_exceeded, within from "@std/internal/runtime/errors.ms",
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
			enc := self.encoder
			self.encoder = zlib_encoder_inactive()
			void enc.close()
			if not tail.is_empty() { return ok(tail) }

			return ok(null)
		}
	}
}

fn move CompressingSource.close() Void! {
	void self.encoder.close()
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

// Closes the decoder and leaves an inactive one behind.
fn var DecompressingSource.retire() Void {
	dec := self.decoder
	self.decoder = zlib_decoder_inactive()
	void dec.close()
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

	return ok(res.get_or(Bytes([])))
}

// Ends the stream: the last plain bytes, or the error a truncated or trailing stream
// raises.
fn var DecompressingSource.finish() Bytes! {
	self.finished = true

	res := self.decoder.end()
	self.retire()
	if res.is_error() { return error(self.fail(res.into_err())) }

	return ok(res.get_or(Bytes([])))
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
	void self.decoder.close()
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

SIZE_FIELD_START UInt := 124
SIZE_FIELD_END UInt := 136

// The size a header block declares, or null past 2^52, where it is not a real member.
fn tar_size(block &Bytes) UInt? {
	first := block.get_or(124, 0).to_uint64()
	var size UInt = 0

	if first >= 128 {
		size = first - 128

		for i in SIZE_FIELD_START + 1..SIZE_FIELD_END {
			if size >= 4503599627370496 { return null }

			size = size * 256 + block.get_or(i, 0).to_uint64()
		}

		if size >= 4503599627370496 { return null }

		return size
	}

	for i in SIZE_FIELD_START..SIZE_FIELD_END {
		digit := block.get_or(i, 0).to_uint64()
		if digit < 48 or digit > 55 { continue }

		size = size * 8 + (digit - 48)
	}

	return size
}

// The decimal number in `from` up to `to` of `data`, or null when a byte is not a
// digit or there are more than `limit` + 1 digits.
fn pax_digits(data &Bytes, from, to, limit UInt) UInt? {
	var value UInt = 0

	for i in from..to {
		digit := data.get_or(i, 0).to_uint64()
		if digit < 48 or digit > 57 or i - from > limit { return null }

		value = value * 10 + digit - 48
	}

	return value
}

// The size a `key=value` record carries from just after its `space` to `end`, or
// null when it is not a valid `size` record.
fn pax_record_size(data &Bytes, space, end UInt) UInt? {
	eq := data.index_of_byte(61, space + 1)
	if eq == null or eq >= end { return null }
	if data.view(space + 1, eq) != "size".view_bytes() { return null }
	if eq + 1 >= end { return null }

	return pax_digits(data, eq + 1, end, 14)
}

// The last `size` a PAX header carries, or null when it has none.
fn pax_size(data &Bytes) UInt? {
	var found UInt? = null
	var pos UInt = 0

	while pos < data.length() {
		space := data.index_of_byte(32, pos)
		if space == null { break }

		length := pax_digits(data, pos, space, 9)
		if length == null { return found }
		if length < 5 or pos + length > data.length() { break }

		value := pax_record_size(data, space, pos + length - 1)
		if value != null { found = value }
		pos += length
	}

	return found
}

fn tar_is_zero(block &Bytes) Bool {
	for byte in block.values() {
		if byte != 0 { return false }
	}
	return true
}

// What a tar header's type flag makes of it: `x` (PAX) and `g`, `L`, `K` carry data for
// the header that follows them, links, directories and devices (`1` to `7`) carry no
// data blocks, and anything else is a member with data.
enum TarKind {
	Pax
	Extension
	NoData
	Member
}

fn tar_kind(flag UInt8) TarKind {
	if flag == b'x' { return TarKind.Pax }
	if flag == b'g' or flag == b'L' or flag == b'K' { return TarKind.Extension }
	if flag >= b'1' and flag <= b'7' { return TarKind.NoData }

	return TarKind.Member
}

// Whether a header of this kind carries data for the header that follows it.
fn is_extension(kind TarKind) Bool {
	return kind == TarKind.Pax or kind == TarKind.Extension
}

// A tar header as framing needs it: its kind and data size, and the padded bytes of
// data that follow.
type TarHeader {
	kind TarKind
	size, padded UInt
}

// Frames a tar byte stream into members (extension headers, the header and
// its data) and unpacks each one with `unpack`, so only one entry is in memory at a
// time.
type TarEntries {
	options ArchiveOptions
	buffer Bytes
	count, total UInt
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

	self.buffer = self.buffer.concat(value)
	return drain_tar(self, out, false)
}

fn var TarEntries.finish(var out &List[ArchiveEntry]) Void! {
	if self.done { return ok() }

	drain_tar(self, out, true)?
	if self.done or self.buffer.is_empty() { return ok() }

	return error(Error("truncated tar", kind: "EBADMSG"))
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

// The header block at `at`, with `override` (a PAX size, or null) applied to a real
// member.
fn read_tar_header(tar &TarEntries, at UInt, override UInt?) TarHeader! {
	block := tar.buffer.slice(at, at + 512)?
	kind := tar_kind(block.get_or(156, 0))
	declared := tar_size(block)
	if declared == null { return error(Error("invalid archive", kind: "EBADMSG")) }

	var size = declared
	extension := is_extension(kind)
	if not extension and override != null { size = override }

	var padded = (size + 511) / 512 * 512

	// Refuse a member that is over a limit from its header, before any of its data is
	// buffered.
	if not extension and padded > 0 { check_member_size(tar, size)? }
	if kind == TarKind.NoData { padded = 0 }
	return ok(TarHeader(kind, size, padded))
}

// The length of a final member the input ended inside: whole when its data is complete
// but its padding is short, as `unpack` accepts it; otherwise 0.
fn short_tar_member(tar &TarEntries, head &TarHeader, at UInt, ended Bool) UInt {
	var slack UInt = 0
	if head.padded > 0 { slack = head.padded - head.size }
	if ended and not is_extension(head.kind) and tar.buffer.length() >= at - slack {
		return tar.buffer.length()
	}

	return 0
}

// The byte length of the member at the start of the buffer, or 0 while its
// end has not arrived. Once the input has ended (`ended`), a final member whose data is
// complete but whose padding is short counts as whole, as `unpack` accepts it.
fn tar_member_length(tar &TarEntries, ended Bool) UInt! {
	var at UInt = 0

	// A PAX `size` record replaces the size field of the header that follows it.
	var override UInt? = null

	while true {
		if tar.buffer.length() < at + 512 { return ok(0) }

		head := read_tar_header(tar, at, override)?
		at += 512 + head.padded
		if tar.buffer.length() < at {
			return ok(short_tar_member(tar, head, at, ended))
		}
		if not is_extension(head.kind) { return ok(at) }

		if head.kind == TarKind.Pax {
			start := at - head.padded
			found := pax_size(tar.buffer.slice(start, start + head.size)?)
			if found != null { override = found }
		}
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
	var member = tar.buffer.slice(0, length)?
	tar.buffer = tar.buffer.slice(length, tar.buffer.length())?

	// Padding the archive ended inside is restored so the end blocks stay
	// block-aligned.
	short := length % 512
	if short != 0 { member = member.concat(tar.end.slice(0, 512 - short)?) }

	for entry in unpack(member.concat(tar.end), ArchiveFormat.Tar, tar.options)? {
		admit_tar_entry(tar, entry.path, entry.directory)?
		tar.count += 1
		tar.total += entry.data.length()
		out.append(entry)
	}

	check_tar_totals(tar)?
}

fn drain_tar(var tar &TarEntries, var out &List[ArchiveEntry], ended Bool) Void! {
	while true {
		if tar.buffer.length() >= 512 and tar_is_zero(tar.buffer.view(0, 512)) {
			tar.done = true
			tar.buffer = join([])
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
	var zeros = BytesBuilder()
	for index in 0..1024 {
		zeros.append(0)
	}
	return through[Bytes, ArchiveEntry](
		input,
		TarEntries(
			options: options.clone(), buffer: join([]), count: 0, total: 0, done: false,
			end: zeros.build(), names: Set[String](), files: Set[String](),
			parents: Set[String]()
		),
	)
}

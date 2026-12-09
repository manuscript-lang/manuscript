// ms: allow_effect std.clock.read
// ms: allow_effect ffi

import (
	Bytes, BytesBuilder, join from "@std/bytes.ms",
	ReadStream, through from "@std/io/io.ms",

	archive_pack, archive_unpack from "@std/internal/archive.ms",
	ZlibDecoder,
	ZlibEncoder,
	zlib_compress,
	zlib_decoder_inactive,
	zlib_decoder_new,
	zlib_decompress,
	zlib_encoder_inactive,
	zlib_encoder_new from "@std/internal/compress.ms",
	limit_exceeded from "@std/internal/errors.ms",
)

// A position or id that is absent.
NO_POS UInt := 18446744073709551615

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
	max_entries UInt? = null
	// Maximum unpacked bytes for each entry; zero admits only empty data.
	max_entry_bytes UInt? = null
	// Maximum unpacked file bytes summed across all entries.
	max_bytes UInt? = null
}

// A supported archive format.
export enum ArchiveFormat {
	Zip  // ZIP files and directories.
	Tar  // TAR files and directories.
}

fn archive_format_code(format ArchiveFormat) Int {
	match format {
		Tar => return 0
		Zip => return 1
	}
}

// Encodes `entries` as `format`. When `max_bytes` is supplied, it bounds the encoded
// output.
export fn pack(
	entries List[ArchiveEntry], format ArchiveFormat, max_bytes UInt? = null
) Bytes! {
	return archive_pack(entries, archive_format_code(format), max_bytes)
}

// Decodes archive `data` in `format`, applying the entry and size limits in
// `options`.
export fn unpack(
	data Bytes, format ArchiveFormat, options ArchiveOptions = ArchiveOptions()
) List[ArchiveEntry]! {
	return archive_unpack(
		data, archive_format_code(format), options.max_entries, options.max_entry_bytes,
		options.max_bytes
	)
}

// A compression format. `Deflate` is raw DEFLATE without a wrapper.
export enum CompressionFormat {
	Gzip  // DEFLATE data wrapped in GZIP headers and a checksum trailer.
	Zlib  // DEFLATE data with ZLIB header and Adler-32 checksum framing.
	Deflate  // Raw DEFLATE without framing.
}

fn compression_format_code(format CompressionFormat) Int {
	match format {
		Gzip => return 0
		Zlib => return 1
		Deflate => return 2
	}
}

// Settings for `compress`: the DEFLATE level (0 to 9, default 6) and an optional limit
// on the encoded output bytes.
export type CompressOptions {
	// Compression level 0 to 9, where 0 stores the data uncompressed and 6 is balanced.
	// Other levels return `EINVAL`.
	level Int = 6
	// Maximum encoded bytes; `null` sets no limit.
	max_bytes UInt? = null
}

// Compresses `data` as `format`. When `options.max_bytes` is supplied, it bounds the
// encoded output.
export fn compress(
	data Bytes, format CompressionFormat, options CompressOptions = CompressOptions()
) Bytes! {
	return zlib_compress(
		data, compression_format_code(format), options.level, options.max_bytes
	)
}

// Decompresses `data` from `format`. Output beyond `max_bytes` stops with
// `EOVERFLOW`.
export fn decompress(
	data Bytes, format CompressionFormat, max_bytes UInt? = null
) Bytes! {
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
	move input ReadStream[Bytes], format CompressionFormat, level Int = 6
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
fn var DecompressingSource.fail(move err Error) Error {
	self.failure = err.clone()
	return err
}

// Decodes `chunk`: the plain bytes it completes, possibly none.
fn var DecompressingSource.inflate(chunk Bytes) Bytes! {
	res := self.decoder.push(chunk)

	if res.is_error() {
		err := self.fail(res.err().clone())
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
	if res.is_error() { return error(self.fail(res.err().clone())) }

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
	move input ReadStream[Bytes], format CompressionFormat, max_bytes UInt? = null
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

// Internal: reads the octal (or base-256) size field of a tar header block; -1 when
// the size is beyond any real member.
fn tar_size(block Bytes) UInt {
	first := block.get_or(124, 0).to_uint64()
	var size UInt = 0

	if first >= 128 {
		size = first - 128

		for i in SIZE_FIELD_START + 1..SIZE_FIELD_END {
			// Past 2^52 the size is not a real member; -1 lets the caller reject it
			// before the arithmetic overflows.
			if size >= 4503599627370496 { return NO_POS }

			size = size * 256 + block.get_or(i, 0).to_uint64()
		}

		if size >= 4503599627370496 { return NO_POS }

		return size
	}

	for i in SIZE_FIELD_START..SIZE_FIELD_END {
		digit := block.get_or(i, 0).to_uint64()
		if digit < 48 or digit > 55 { continue }

		size = size * 8 + (digit - 48)
	}

	return size
}

// The decimal number in `from` up to `to` of `data`, or `NO_POS` when a byte is not a
// digit or there are more than `limit` + 1 digits.
fn pax_digits(data Bytes, from, to, limit UInt) UInt {
	var value UInt = 0

	for i in from..to {
		digit := data.get_or(i, 0).to_uint64()
		if digit < 48 or digit > 57 or i - from > limit { return NO_POS }

		value = value * 10 + digit - 48
	}

	return value
}

// The size a `key=value` record carries from just after its `space` to `end`, or
// `NO_POS` when it is not a valid `size` record.
fn pax_record_size(data Bytes, space, end UInt) UInt {
	eq := data.index_of_byte(61, space + 1)
	if eq == null or eq >= end { return NO_POS }
	if data.view(space + 1, eq) != "size".view_bytes() { return NO_POS }
	if eq + 1 >= end { return NO_POS }

	return pax_digits(data, eq + 1, end, 14)
}

// Internal: the decimal `size` among the `length key=value\n` records of a PAX
// extended header, or `NO_POS`.
fn pax_size(data Bytes) UInt {
	var found UInt = NO_POS
	var pos UInt = 0

	while pos < data.length() {
		space := data.index_of_byte(32, pos)
		if space == null { break }

		length := pax_digits(data, pos, space, 9)
		if length == NO_POS { return found }
		if length < 5 or pos + length > data.length() { break }

		value := pax_record_size(data, space, pos + length - 1)
		if value != NO_POS { found = value }
		pos += length
	}

	return found
}

fn tar_is_zero(block Bytes) Bool {
	for byte in block.values() {
		if byte != 0 { return false }
	}
	return true
}

// Whether `value` is over `cap`, when there is one.
fn over_cap(value UInt, cap UInt?) Bool {
	if cap == null { return false }
	return value > cap
}

// 'x', 'g', 'L' and 'K' carry data for the header that follows them.
fn tar_extension(flag Int) Bool {
	return flag == 120 or flag == 103 or flag == 76 or flag == 75
}

// A tar header as framing needs it: its type flag and data size, and the padded bytes
// of data that follow.
type TarHeader {
	flag Int
	size, padded UInt
	extension Bool
}

// Internal: frames a tar byte stream into members (extension headers, the header and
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

// Internal: fails with `EOVERFLOW` when a member of `size` data bytes exceeds
// `max_entry_bytes` or would take the archive past `max_bytes`.
fn TarEntries.check_size(size UInt) Void! {
	if over_cap(size, self.options.max_entry_bytes) {
		return error(limit_exceeded())
	}
	if over_cap(self.total + size, self.options.max_bytes) {
		return error(limit_exceeded())
	}
}

// Fails when the members unpacked so far are over `max_entries` or `max_bytes`.
fn TarEntries.check_totals() Void! {
	if over_cap(self.count, self.options.max_entries) { return error(limit_exceeded()) }
	if over_cap(self.total, self.options.max_bytes) { return error(limit_exceeded()) }
}

// The header block at `at`, with `override` (a PAX size, or `NO_POS`) applied to a
// real member.
fn TarEntries.header(at, override UInt) TarHeader! {
	block := self.buffer.slice(at, at + 512)?
	flag := block.get_or(156, 0).to_int()
	var size = tar_size(block)
	if size == NO_POS { return error(Error("invalid archive", kind: "EBADMSG")) }

	extension := tar_extension(flag)
	if not extension and override != NO_POS { size = override }

	var padded = (size + 511) / 512 * 512

	// Refuse a member that is over a limit from its header, before any of its data is
	// buffered.
	if not extension and padded > 0 { self.check_size(size)? }

	// Links, directories and devices carry no data blocks.
	if flag >= 49 and flag <= 55 { padded = 0 }
	return ok(TarHeader(flag, size, padded, extension))
}

// The length of a final member the input ended inside: whole when its data is complete
// but its padding is short, as `unpack` accepts it; otherwise 0.
fn TarEntries.short_member(head TarHeader, at UInt, ended Bool) UInt {
	var slack UInt = 0
	if head.padded > 0 { slack = head.padded - head.size }
	if ended and not head.extension and self.buffer.length() >= at - slack {
		return self.buffer.length()
	}

	return 0
}

// Internal: the byte length of the member at the start of the buffer, or 0 while its
// end has not arrived. Once the input has ended (`ended`), a final member whose data is
// complete but whose padding is short counts as whole, as `unpack` accepts it.
fn TarEntries.member_length(ended Bool) UInt! {
	var at UInt = 0

	// A PAX `size` record replaces the size field of the header that follows it.
	var override UInt = NO_POS

	while true {
		if self.buffer.length() < at + 512 { return ok(0) }

		head := self.header(at, override)?
		at += 512 + head.padded
		if self.buffer.length() < at { return ok(self.short_member(head, at, ended)) }
		if not head.extension { return ok(at) }

		if head.flag == 120 {
			start := at - head.padded
			found := pax_size(self.buffer.slice(start, start + head.size)?)
			if found != NO_POS { override = found }
		}
	}
}

// Internal: applies `unpack`'s whole-archive path rules across members: no duplicate
// path, no file that is also a directory, and no entry below a file.
fn var TarEntries.admit(path String, directory Bool) Void! {
	invalid Void! := error(Error("invalid archive", kind: "EBADMSG"))
	if self.names.contains(path.clone()) { return invalid }
	if not directory and self.parents.contains(path.clone()) { return invalid }

	var dir = path.clone()

	while true {
		slash := dir.last_index_of("/")
		if slash == null { break }

		dir = dir.view(0, slash).clone()
		if self.files.contains(dir) { return invalid }

		self.parents.add(dir.clone())
	}

	if not directory { self.files.add(path.clone()) }
	self.names.add(path.clone())
}

// Splits the first `length` bytes off the buffer and unpacks them as one member into
// `out`.
fn var TarEntries.take(length UInt, var out List[ArchiveEntry]) Void! {
	var member = self.buffer.slice(0, length)?
	self.buffer = self.buffer.slice(length, self.buffer.length())?

	// Padding the archive ended inside is restored so the end blocks stay
	// block-aligned.
	short := length % 512
	if short != 0 { member = member.concat(self.end.slice(0, 512 - short)?) }

	for entry in unpack(member.concat(self.end), ArchiveFormat.Tar, self.options)? {
		self.admit(entry.path.clone(), entry.directory)?
		self.count += 1
		self.total += entry.data.length()
		out.append(entry)
	}

	self.check_totals()?
}

// Internal: emits the members the buffer holds completely. `ended` means no more
// input will come.
fn var TarEntries.drain(var out List[ArchiveEntry], ended Bool) Void! {
	while true {
		if self.buffer.length() >= 512 and tar_is_zero(self.buffer.view(0, 512)) {
			self.done = true
			self.buffer = join([])
			return ok(void)
		}

		length := self.member_length(ended)?
		if length == 0 { return ok(void) }

		self.take(length, out)?
	}
}

fn var TarEntries.step(move value Bytes, var out List[ArchiveEntry]) Void! {
	if self.done { return ok() }

	self.buffer = self.buffer.concat(value)
	return self.drain(out, false)
}

fn var TarEntries.finish(var out List[ArchiveEntry]) Void! {
	if self.done { return ok() }

	self.drain(out, true)?
	if self.done or self.buffer.is_empty() { return ok() }

	return error(Error("truncated tar", kind: "EBADMSG"))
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
	move input ReadStream[Bytes], options ArchiveOptions = ArchiveOptions()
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

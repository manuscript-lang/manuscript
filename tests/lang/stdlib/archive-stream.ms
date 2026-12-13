// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes, BytesBuilder, join from "@std/bytes.ms",
	ArchiveEntry, ArchiveFormat, ArchiveOptions, CompressionFormat, compress,
	compressed, decompress, decompressed, pack, tar_entries,
	unpack from "@std/io/archive.ms",
	ReadStream, Source from "@std/io/io.ms",
	lines from "@std/io/steps.ms",
	expect_equal, fail from "@std/test/test.ms",
)

// Hands out the chunks in order, then ends.
type Chunks {
	data Bytes
	size, at UInt
}

fn var Chunks.next() Bytes?! {
	if self.at >= self.data.length() { return ok(null) }

	var end = self.at + self.size
	if end > self.data.length() { end = self.data.length() }

	piece := self.data.slice(self.at, end)?
	self.at = end
	return ok(piece)
}

fn move Chunks.close() Void! {
	return ok()
}

fn chunked(data Bytes, size UInt) ReadStream[Bytes] {
	return ReadStream[Bytes](Chunks(data, size, 0))
}

fn read_all(input ReadStream[Bytes]) Bytes! {
	var source = input
	var out List[Bytes] = []

	while true {
		next := source.next()?
		data := next

		if data != null {
			out.append(data)
		} else {
			break
		}
	}

	return ok(join(out))
}

test "compression streams round trip all formats under every chunk size" {
	text := "compress me compress me compress me".to_bytes()

	for format in [
		CompressionFormat.Gzip, CompressionFormat.Zlib, CompressionFormat.Deflate
	] {
		size_list List[UInt] := [1, 5, 64]

		for size in size_list {
			packed := read_all(compressed(chunked(text.clone(), size), format))?
			if (decompress(packed.clone(), format)?) != text {
				return fail(f"whole decode, size {size}")
			}

			restored := read_all(decompressed(chunked(packed.clone(), size), format))?
			if restored != text { return fail(f"stream round trip, size {size}") }
		}
	}
}

test "decompressed streams preserve lines across decoder output batches" {
	data := "archive line input\n".repeat(3500).to_bytes()

	for format in [
		CompressionFormat.Gzip, CompressionFormat.Zlib, CompressionFormat.Deflate
	] {
		packed := compress(data.clone(), format)?
		var rows = lines(decompressed(chunked(packed, 32768), format))
		var count = 0

		while true {
			next := rows.next()?
			line := next

			if line != null {
				expect_equal(line, "archive line input")?
				count += 1
			} else {
				break
			}
		}

		expect_equal(count, 3500)?
	}
}

test "decompression budget, garbage and level are errors" {
	text := "compress me compress me compress me".to_bytes()
	packed := read_all(compressed(chunked(text.clone(), 7), CompressionFormat.Gzip))?
	limited := read_all(decompressed(chunked(packed, 7), CompressionFormat.Gzip, 4))
	expect_equal(limited.err().kind, "EOVERFLOW")?

	garbage := read_all(decompressed(chunked(text.clone(), 7), CompressionFormat.Gzip))
	expect_equal(garbage.err().kind, "EBADMSG")?

	whole := compress(text.clone(), CompressionFormat.Gzip)?
	head := whole.slice(0, 12)?
	truncated := read_all(decompressed(chunked(head, 5), CompressionFormat.Gzip))
	expect_equal(truncated.err().kind, "EBADMSG")?

	level := read_all(compressed(chunked(text, 7), CompressionFormat.Gzip, 10))
	expect_equal(level.err().kind, "EINVAL")?
}

fn sample() List[ArchiveEntry] {
	return [
		ArchiveEntry("dir", "".to_bytes(), directory: true),
		ArchiveEntry("dir/a.txt", "alpha".to_bytes(), directory: false),
		ArchiveEntry("big.bin", "x".repeat(1300).to_bytes(), directory: false),
		ArchiveEntry("empty", "".to_bytes(), directory: false)
	]
}

fn read_entries(
	input ReadStream[Bytes], options &ArchiveOptions = ArchiveOptions()
) List[ArchiveEntry]! {
	var entries = tar_entries(input, options)
	var out List[ArchiveEntry] = []

	while true {
		next := entries.next()?
		entry := next

		if entry != null {
			out.append(entry)
		} else {
			break
		}
	}

	return ok(out)
}

test "tar entries match unpack under every chunk size" {
	archive := pack(sample(), ArchiveFormat.Tar)?
	expected := unpack(archive.clone(), ArchiveFormat.Tar)?
	size_list List[UInt] := [1, 100, 511, 512, 513, 4096]

	for size in size_list {
		got := read_entries(chunked(archive.clone(), size))?
		if got != expected { return fail(f"chunk size {size}") }
	}
}

test "tar entries enforce limits and report truncation" {
	archive := pack(sample(), ArchiveFormat.Tar)?
	few := read_entries(chunked(archive.clone(), 700), ArchiveOptions(max_entries: 2))
	expect_equal(few.err().kind, "EOVERFLOW")?

	big := read_entries(
		chunked(archive.clone(), 700), ArchiveOptions(max_entry_bytes: 100)
	)
	expect_equal(big.err().kind, "EOVERFLOW")?

	total := read_entries(
		chunked(archive.clone(), 700), ArchiveOptions(max_bytes: 1000)
	)
	expect_equal(total.err().kind, "EOVERFLOW")?

	cut := read_entries(chunked(archive.slice(0, 1000).get_or("".to_bytes()), 300))
	expect_equal(cut.err().kind, "EBADMSG")?
}

// Sends its bytes once, then fails every read, so a reader that waits for data it
// should have refused sees `EIO`.
type HeaderThenFail {
	head Bytes
	sent Bool
}

fn var HeaderThenFail.next() Bytes?! {
	if self.sent { return error(Error("pulled past the header", kind: "EIO")) }

	self.sent = true
	return ok(self.head.clone())
}

fn move HeaderThenFail.close() Void! {
	return ok()
}

test "tar entries refuse an oversized member from its header" {
	archive := pack(
		[ArchiveEntry("f", "x".repeat(4000).to_bytes(), directory: false)],
		ArchiveFormat.Tar
	)?
	header := archive.slice(0, 512)?
	entry := read_entries(
		ReadStream[Bytes](HeaderThenFail(header.clone(), false)),
		ArchiveOptions(max_entry_bytes: 10)
	)
	expect_equal(entry.err().kind, "EOVERFLOW")?

	total := read_entries(
		ReadStream[Bytes](HeaderThenFail(header.clone(), false)),
		ArchiveOptions(max_bytes: 10)
	)
	expect_equal(total.err().kind, "EOVERFLOW")?
}

test "tar entries reject a base-256 size that overflows as invalid" {
	archive := pack(
		[ArchiveEntry("f", "hi".to_bytes(), directory: false)], ArchiveFormat.Tar
	)?
	var bad = BytesBuilder()

	for index in 0..archive.length() {
		var byte = archive[index]
		if index >= 124 and index < 136 { byte = 255 }
		bad.append(byte)
	}

	got := read_entries(chunked(bad.build(), 4096))
	expect_equal(got.err().kind, "EBADMSG")?
}

test "tar entries reject a non-octal size byte as unpack does" {
	archive := pack(
		[ArchiveEntry("f", "hi".to_bytes(), directory: false)], ArchiveFormat.Tar
	)?
	bad := with_byte(archive, 125, 120)
	expect_equal(unpack(bad.clone(), ArchiveFormat.Tar).err().kind, "EBADMSG")?
	expect_equal(read_entries(chunked(bad, 4096)).err().kind, "EBADMSG")?
}

test "tar entries reject a malformed PAX size record as unpack does" {
	var archive = BytesBuilder()
	records := "9 size=x\n".to_bytes()
	archive.append_bytes(header("pax", records.length(), 120))
	archive.append_bytes(padded(records))
	archive.append_bytes(header("f", 0, 48))
	archive.append_bytes(padded("x".to_bytes()))

	index_end UInt := 1024
	for index in 0..index_end {
		archive.append(0)
	}

	bytes := archive.build()
	expect_equal(unpack(bytes.clone(), ArchiveFormat.Tar).err().kind, "EBADMSG")?
	expect_equal(read_entries(chunked(bytes, 4096)).err().kind, "EBADMSG")?
}

test "decompressed streams reject bytes after the payload as decompress does" {
	text := "tail check ".repeat(50).to_bytes()

	for format in [
		CompressionFormat.Gzip, CompressionFormat.Zlib, CompressionFormat.Deflate
	] {
		packed := compress(text.clone(), format)?
		junk := packed.concat("junk".to_bytes())
		expect_equal((decompress(junk.clone(), format)).err().kind, "EBADMSG")?

		size_list List[UInt] := [1, 7, 4096]

		for size in size_list {
			got := read_all(decompressed(chunked(junk.clone(), size), format))
			expect_equal(got.err().kind, "EBADMSG")?
		}
	}
}

// One member of a tar archive: a file's header and data block, or a directory's header.
fn member(path &String, directory Bool) Bytes! {
	data := if directory { "".to_bytes() } else { "x".to_bytes() }
	archive := pack([ArchiveEntry(path.clone(), data, directory)], ArchiveFormat.Tar)?
	return archive.slice(0, if directory { 512 } else { 1024 })
}

// Paths ending in `/` are directories.
fn members(paths &List[String]) Bytes! {
	var archive = join([])

	for path in paths {
		directory := path.ends_with("/")
		name := if directory {
			path.view(0, path.length() - 1).clone()
		} else {
			path.clone()
		}
		archive = archive.concat(member(name, directory)?)
	}

	var end = BytesBuilder()
	index_end UInt := 1024
	for index in 0..index_end {
		end.append(0)
	}
	return ok(archive.concat(end.build()))
}

test "tar entries reject duplicate and conflicting paths as unpack does" {
	cases := [
		["same.txt", "same.txt"], ["a/", "a"], ["a", "a/b"], ["a/b", "a"],
		["a", "a/b/c/"]
	]

	for paths in cases {
		archive := members(paths)?
		expected := unpack(archive.clone(), ArchiveFormat.Tar)
		expect_equal(expected.is_error(), true)?

		size_list List[UInt] := [1, 512, 700, 4096]

		for size in size_list {
			got := read_entries(chunked(archive.clone(), size))
			expect_equal(got.err().kind, expected.err().kind)?
		}
	}
}

test "tar entries accept distinct paths and sibling directories" {
	archive := members(["a/", "a/b", "a/c/", "a/c/d", "e"])?
	expected := unpack(archive.clone(), ArchiveFormat.Tar)?
	expect_equal(read_entries(chunked(archive, 700))?, expected)?
}

// A ustar header block with a valid checksum.
fn header(name &String, size UInt, flag Int) Bytes {
	var block List[Int] = []
	index_end UInt := 512
	for index in 0..index_end {
		block.append(0)
	}

	label := name.to_bytes()
	for index in 0..label.length() {
		block[index] = label.get_or(index, 0).to_int()
	}

	var left = size
	index_end UInt := 11

	for index in 0..index_end {
		block[134 - index] = (48 + left % 8).to_int() or 0
		left /= 8
	}

	block[156] = flag

	magic := "ustar".to_bytes()
	index_end UInt := 5
	for index in 0..index_end {
		block[257 + index] = magic.get_or(index, 0).to_int()
	}
	block[263] = 48
	block[264] = 48

	index_end UInt := 156
	for index in 148..index_end {
		block[index] = 32
	}

	var sum = block.sum()
	var rest = sum
	index_end UInt := 6

	for index in 0..index_end {
		block[153 - index] = 48 + rest % 8
		rest /= 8
	}

	block[154] = 0
	block[155] = 32

	var out = BytesBuilder()
	for byte in block {
		out.append(byte.to_uint8() or 0)
	}
	return out.build()
}

// Zero-pads `data` to a whole 512-byte block.
fn padded(data &Bytes) Bytes {
	var out = BytesBuilder()
	out.append_bytes(data.clone())
	for index in 0..(512 - data.length() % 512) % 512 {
		out.append(0)
	}
	return out.build()
}

test "tar entries frame members by a PAX size override as unpack does" {
	var archive = BytesBuilder()
	records := "9 size=1\n".to_bytes()
	archive.append_bytes(header("pax", records.length(), 120))
	archive.append_bytes(padded(records))
	archive.append_bytes(header("f", 0, 48))
	archive.append_bytes(padded("x".to_bytes()))

	index_end UInt := 1024
	for index in 0..index_end {
		archive.append(0)
	}

	bytes := archive.build()
	expected := unpack(bytes.clone(), ArchiveFormat.Tar)?
	expect_equal(expected.length(), 1)?
	expect_equal(expected[0].data, "x".to_bytes())?

	size_list List[UInt] := [1, 512, 1536, 4096]
	for size in size_list {
		expect_equal(read_entries(chunked(bytes.clone(), size))?, expected)?
	}
}

// Replaces the byte at `at` with `value`.
fn with_byte(data &Bytes, at UInt, value Int) Bytes {
	var out = BytesBuilder()
	out.append_bytes(data.slice(0, at).get_or("".to_bytes()))
	out.append(value.to_uint8() or 0)
	out.append_bytes(data.slice(at + 1, data.length()).get_or("".to_bytes()))
	return out.build()
}

test "gzip rejects reserved flags in whole and fragmented member headers" {
	text := "gzip flags".to_bytes()
	packed := compress(text.clone(), CompressionFormat.Gzip)?

	for flags in [0, 1, 32, 64, 128, 224] {
		member := with_byte(packed.clone(), 3, flags)

		if flags < 32 {
			expect_equal(decompress(member.clone(), CompressionFormat.Gzip)?, text)?

			size_list List[UInt] := [1, 9, 4096]

			for size in size_list {
				decoded := read_all(
					decompressed(
						chunked(member.clone(), size), CompressionFormat.Gzip
					)
				)?
				expect_equal(decoded, text)?
			}

			continue
		}

		for input in [member.clone(), packed.concat(member)] {
			whole := decompress(input.clone(), CompressionFormat.Gzip)
			expect_equal(whole.err().kind, "EBADMSG")?

			size_list List[UInt] := [1, 9, 4096]

			for size in size_list {
				streamed := read_all(
					decompressed(
						chunked(input.clone(), size), CompressionFormat.Gzip
					)
				)
				expect_equal(streamed.err().kind, "EBADMSG")?
			}
		}
	}
}

// "ok" with the entries' paths and sizes, or the error kind.
fn outcome(entries &List[ArchiveEntry]!) String {
	if entries.is_error() { return entries.err().kind.clone() or "none" }

	var text = "ok"
	for entry in entries.get() {
		text += f" {entry.path}:{entry.data.length()}:{entry.directory}"
	}
	return text
}

test "tar entries and unpack agree on corrupted and truncated archives" {
	archive := pack(sample(), ArchiveFormat.Tar)?
	var cases List[Bytes] = []

	// Header fields (name, size, checksum, type) and data bytes of each member, set to
	// boundary values.
	at_list List[UInt] := [
		0, 1, 100, 124, 125, 130, 135, 148, 155, 156, 257, 512, 700, 1024, 1536, 2048
	]
	for at in at_list {
		for value in [0, 55, 56, 120, 255] {
			cases.append(with_byte(archive.clone(), at, value))
		}
	}

	// Truncations, including mid-block and exactly on member boundaries.
	cut_list List[UInt] := [0, 1, 511, 512, 513, 1024, 1500, 2047, 2048, 2561, 3000]
	for cut in cut_list {
		cases.append(archive.slice(0, cut).get_or("".to_bytes()))
	}

	// Bytes after the end blocks: a tar has no trailer, so both readers stop at the
	// first zero block.
	cases.append(archive.concat("junk".to_bytes()))
	cases.append(archive.concat("j".repeat(1024).to_bytes()))

	for index in 0..cases.length() {
		expected := outcome(unpack(cases[index].clone(), ArchiveFormat.Tar))
		size_list List[UInt] := [1, 97, 512, 4096]

		for size in size_list {
			got := outcome(read_entries(chunked(cases[index].clone(), size)))
			if got != expected {
				return fail(
					f"case {index}, chunk {size}: unpack {expected}, stream {got}"
				)
			}
		}
	}
}
// expect-exit: 0
// expect-tests: passed=15 failed=0

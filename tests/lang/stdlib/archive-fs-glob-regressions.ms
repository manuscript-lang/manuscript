// conform: tags=stdlib,tier-io
// conform: phase=test
import (
	ArchiveEntry, ArchiveFormat, CompressionFormat, compress, decompress, pack,
	tar_entries from "@std/io/archive.ms",
	from_bytes from "@std/io/streams.ms",
	open_read, read_file, temporary, write_file from "@std/os/fs.ms",
	posix from "@std/os/path.ms",
	expect_equal, expect_ok from "@std/test/test.ms",
)

test "nested extglob does not blow up exponentially" {
	g := posix(".").compile_glob("+(+(+(+(+(+(+(+(+(+(a))))))))))b")?
	expect_equal(g.matches("aaaaaaaaaa")?, false)?
	expect_equal(g.matches("aaaaaaaaaab")?, true)?

	long := "a".repeat(2000)
	lit := posix(".").compile_glob(long)?
	expect_equal(lit.matches(long)?, true)?
	expect_equal(lit.matches(long + "b")?, false)?
}

test "decompress and read_file accept UInt limits above INT64_MAX" {
	above_i64 UInt := 9223372036854775808
	payload := "hello world".view_bytes().clone()
	gz := compress(payload, CompressionFormat.Gzip)?
	out := decompress(gz, CompressionFormat.Gzip, above_i64)?
	expect_equal(out, payload)?

	dir := temporary("fs-limit-")?
	path := f"{dir.path()}/sample.txt"
	write_file(path, "0123456789").wait()?

	whole := read_file(path, max_bytes: above_i64).wait()?
	expect_equal(whole.length(), 10)?

	file := open_read(path)?
	huge_cap UInt := 1099511627776
	chunk := file.read(huge_cap)?
	expect_equal(chunk != null, true)?
	if chunk != null { expect_equal(chunk.length(), 10)? }
	file.close()?
}

test "tar_entries streams chunked archives accurately" {
	var entries = List[ArchiveEntry]()
	for i in 0..40 {
		entries.append(ArchiveEntry(
			path: f"dir/file_{i}.txt", directory: false,
			data: f"payload-{i}-".repeat(50).view_bytes().clone()
		))
	}

	tar := pack(entries, ArchiveFormat.Tar)?
	var stream = tar_entries(from_bytes(tar, chunk_bytes: 257))
	var got UInt = 0

	while true {
		item := stream.next()?
		if item == null { break }

		got += 1
	}

	expect_equal(got, 40)?
	expect_ok(stream.close())?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0

// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	WriteStream, pipe from "@std/io/io.ms",
	buffered_reader,
	buffered_writer,
	collect,
	from_bytes,
	read_all from "@std/io/streams.ms",
	one_byte from "@std/test/iotest.ms",
	expect_equal, expect_error from "@std/test/test.ms",
)

test "buffered_writer batches small writes and flushes on close" {
	var ch = pipe[Bytes](16)
	var writer = buffered_writer(ch.writer(), buffer_bytes: 8)
	writer.write("ab".to_bytes())?
	writer.write("cd".to_bytes())?
	writer.write("ef".to_bytes())?

	// 6 bytes buffered (< 8), so adding 4 bytes flushes "abcdef" first.
	writer.write("ghij".to_bytes())?

	// Large write (>= 8) flushes pending "ghij" and writes itself directly.
	writer.write("0123456789".to_bytes())?
	writer.write("!".to_bytes())?
	writer.close()?

	chunks := collect(ch.reader())?
	expect_equal(chunks.length(), 4)?
	expect_equal(chunks[0], "abcdef".to_bytes())?
	expect_equal(chunks[1], "ghij".to_bytes())?
	expect_equal(chunks[2], "0123456789".to_bytes())?
	expect_equal(chunks[3], "!".to_bytes())?
}

test "buffered_writer flush drains partial buffer and rejects invalid size" {
	var ch = pipe[Bytes](8)
	var writer = buffered_writer(ch.writer(), buffer_bytes: 16)
	writer.write("hi".to_bytes())?
	writer.flush()?
	writer.close()?
	expect_equal(read_all(ch.reader())?, "hi".to_bytes())?

	var bad_pipe = pipe[Bytes](4)
	var bad = buffered_writer(bad_pipe.writer(), buffer_bytes: 0)
	expect_equal((expect_error(bad.write("x".to_bytes()))?).kind, "EINVAL")?
	expect_equal((expect_error(bad.flush())?).kind, "EINVAL")?
}

test "buffered_reader coalesces small chunks and passes large chunks through" {
	source := one_byte(from_bytes("abcdefghij".to_bytes()))
	chunks := collect(buffered_reader(source, chunk_bytes: 4))?
	expect_equal(chunks.length(), 3)?
	expect_equal(chunks[0], "abcd".to_bytes())?
	expect_equal(chunks[1], "efgh".to_bytes())?
	expect_equal(chunks[2], "ij".to_bytes())?

	large := collect(
		buffered_reader(
			from_bytes("0123456789".to_bytes(), chunk_bytes: 10),
			chunk_bytes: 4,
		)
	)?
	expect_equal(large.length(), 1)?
	expect_equal(large[0], "0123456789".to_bytes())?

	var bad = buffered_reader(from_bytes("x".to_bytes()), chunk_bytes: 0)
	expect_equal((expect_error(bad.next())?).kind, "EINVAL")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0

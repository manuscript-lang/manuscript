// conform: tags=stdlib-io,stdlib-archive,stdlib-concurrency,promises
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	rate_limiter from "@std/concurrency/resilience.ms",
	CompressionFormat, decompressed from "@std/io/archive.ms",
	lines from "@std/io/steps.ms",
	from_bytes from "@std/io/streams.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
	milliseconds, nanoseconds, sleep from "@std/time.ms",
)

test "ReadStream.next(timeout: 0) preserves non-timeout errors" {
	var bad_chunk = from_bytes("hello".to_bytes(), chunk_bytes: 0)
	res1 := bad_chunk.next(timeout: nanoseconds(0))
	expect_true(res1.is_error())?
	expect_equal(res1.err().kind, "EINVAL")?

	var bad_utf8 = lines(from_bytes(Bytes([0xFF])))
	res2 := bad_utf8.next(timeout: nanoseconds(0))
	expect_true(res2.is_error())?
	expect_equal(res2.err().kind, "EBADMSG")?
}

test "DecompressingSource latches EOF decompression errors across repeated next calls" {
	var stream = decompressed(
		from_bytes(Bytes([0x1F, 0x8B, 0x08, 0x00, 0x00])), CompressionFormat.Gzip, null
	)
	first := stream.next()
	expect_true(first.is_error())?
	expect_equal(first.err().kind, "EBADMSG")?

	second := stream.next()
	expect_true(second.is_error())?
	expect_equal(second.err().kind, "EBADMSG")?
}

test "RateLimiter does not bank fractional refill credit while full" {
	var limiter = rate_limiter(10, burst: 1)?
	sleep(milliseconds(60)).wait()?
	expect_true(limiter.try_acquire())?
	sleep(milliseconds(50)).wait()?
	expect_false(limiter.try_acquire())?
}

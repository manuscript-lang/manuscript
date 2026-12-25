// conform: tags=stdlib-io,stdlib-archive,stdlib-concurrency,promises
// conform: phase=test
import (
	Bytes from "@std/bytes.ms",
	rate_limiter from "@std/concurrency/resilience.ms",
	CompressionFormat, decompressed from "@std/io/archive.ms",
	lines from "@std/io/steps.ms",
	from_bytes from "@std/io/streams.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
	hours, milliseconds, monotonic, nanoseconds from "@std/time.ms",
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
	expect_equal(limiter.interval, milliseconds(100))?

	// Scale the interval so time spent running the test cannot supply a token.
	// Simulate 60% of an interval while full, then 50% after taking the token.
	limiter.interval = hours(10)
	limiter.stamp = limiter.stamp.shift(hours(-6))

	before := monotonic()
	expect_true(limiter.try_acquire())?
	expect_true(limiter.stamp.compare(before) >= 0)?
	expect_true(limiter.stamp.compare(monotonic()) <= 0)?
	limiter.stamp = limiter.stamp.shift(hours(-5))
	expect_false(limiter.try_acquire())?

	// The failed attempt must retain the half interval earned while empty.
	limiter.stamp = limiter.stamp.shift(hours(-5))
	expect_true(limiter.try_acquire())?
}

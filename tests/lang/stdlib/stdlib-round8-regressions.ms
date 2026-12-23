// conform: tags=stdlib-time,stdlib-url,stdlib-image,stdlib-path,tier-stdlib
// conform: phase=test
// Regression tests for Round 8 stdlib fixes:
// 1. Timestamp.calendar normalizes nanos before zone lookup (DST boundary) and
//    floor_mod handles min_int without signed overflow
// 2. url.parse rejects invalid UTF-8 percent-escapes in hostnames
// 3. decode_bmp validates the "BM" file signature
// 4. Path.to_namespaced_path preserves forward-slash Windows device paths (//./...)
import (
	BytesBuilder from "@std/bytes.ms",
	decode_bmp, encode_bmp from "@std/image/bmp.ms",
	min_int from "@std/math/math.ms",
	parse_url from "@std/net/url.ms",
	windows from "@std/os/path.ms",
	expect_equal, expect_true from "@std/test/test.ms",
	Timestamp from "@std/time.ms",
)

test "Timestamp.calendar normalizes DST carry and floor_mod handles min_int" {
	// 2024-03-10T06:59:59Z is 1s before America/New_York spring-forward (07:00:00Z ->
	// 03:00:00 EDT). Adding +2s via nanos must cross into EDT (-04:00).
	dst := Timestamp(seconds: 1710053999, nanos: 2000000000)
	cal := dst.calendar("America/New_York")?
	expect_equal(cal.hour, 3)?
	expect_equal(cal.second, 1)?
	expect_equal(cal.offset_seconds, -14400)?
	expect_equal(cal.zone, "EDT")?

	// min_int seconds or nanos previously overflowed floor_mod(a, b) = a - floor_div*b.
	edge_nanos := Timestamp(seconds: 0, nanos: min_int)
	edge_cal := edge_nanos.calendar("UTC")?
	expect_equal(edge_cal.nanosecond, 145224192)?
	expect_true(edge_nanos.to_string().ends_with(".145224192Z"))?

	edge_secs := Timestamp(seconds: min_int, nanos: 0).calendar("UTC")?
	expect_equal(edge_secs.hour, 8)?
	expect_equal(edge_secs.minute, 29)?
	expect_equal(edge_secs.second, 52)?
}

test "url.parse rejects invalid UTF-8 percent-escapes in hostnames" {
	for raw in ["http://example%80.com/path", "http://%FF/a", "http://[::1%25%FF]/a"] {
		got := parse_url(raw)
		expect_true(got.is_error())?
		expect_equal(got.err().kind, "EBADMSG")?
	}
}

test "decode_bmp rejects non-BMP magic signature" {
	raw := encode_bmp(1, 1, 3, [255, 0, 0])?
	var corrupted = BytesBuilder()
	corrupted.append(b'X')
	corrupted.append(b'X')
	corrupted.append_bytes(raw.view(2, raw.length()))

	got := decode_bmp(corrupted.build(), null)
	expect_true(got.is_error())?
	expect_equal(got.err().kind, "EBADMSG")?
}

test "Path.to_namespaced_path preserves forward-slash Windows device paths" {
	expect_equal(windows("//./pipe/foo").to_namespaced_path().text, "\\\\.\\pipe\\foo")?
	expect_equal(windows("//./COM1").to_namespaced_path().text, "\\\\.\\COM1")?
}

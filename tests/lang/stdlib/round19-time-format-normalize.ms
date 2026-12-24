// conform: tags=testing,tier-stdlib
// conform: phase=test

import (
	expect_equal from "@std/test/test.ms",
	Timestamp from "@std/time.ms",
)

test "Timestamp.format normalizes negative nanos across second boundary" {
	ts := Timestamp(seconds: 0, nanos: -100000000)
	formatted := ts.format("YYYY-MM-DD HH:mm:ss.SSS ZZ zone", "UTC")?
	expect_equal(formatted, "1969-12-31 23:59:59.900 +00:00 UTC")?

	cal := ts.calendar("UTC")?
	expect_equal(cal.year, 1969)?
	expect_equal(cal.second, 59)?
	expect_equal(cal.nanosecond, 900000000)?
}

test "Timestamp.format normalizes overflowing nanos across second boundary" {
	ts := Timestamp(seconds: 0, nanos: 1500000000)
	formatted := ts.format("YYYY-MM-DD HH:mm:ss.SSS ZZ zone", "UTC")?
	expect_equal(formatted, "1970-01-01 00:00:01.500 +00:00 UTC")?
}

test "Timestamp.format normalizes nanos across DST transition" {
	// 2024-03-10 07:00:00 UTC is the US spring-forward instant (America/New_York EST ->
	// EDT).
	spring_forward := 1710054000
	before_dst := Timestamp(seconds: spring_forward, nanos: -100000000)
	expect_equal(
		before_dst.format("YYYY-MM-DD HH:mm:ss.SSS ZZ zone", "America/New_York")?,
		"2024-03-10 01:59:59.900 -05:00 EST"
	)?

	after_dst := Timestamp(seconds: spring_forward - 1, nanos: 1500000000)
	expect_equal(
		after_dst.format("YYYY-MM-DD HH:mm:ss.SSS ZZ zone", "America/New_York")?,
		"2024-03-10 03:00:00.500 -04:00 EDT"
	)?
}

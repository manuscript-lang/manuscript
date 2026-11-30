// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	stringify from "@std/data/json.ms",
	expect_equal, expect_error, expect_false, expect_true from "@std/test/test.ms",
	CalendarDate, calendar_date, parse_date from "@std/time.ms",
)

test "calendar_date and parse_date validate Gregorian dates" {
	d := calendar_date(2026, 11, 30)?
	expect_equal(d.year, 2026)?
	expect_equal(d.month, 11)?
	expect_equal(d.day, 30)?
	expect_equal(d.to_string(), "2026-11-30")?
	expect_equal(d.weekday(), 1)?
	expect_equal(d.day_of_year(), 334)?
	expect_false(d.is_leap_year())?
	expect_equal(parse_date("2026-11-30")?, d)?
	expect_equal((parse_date("0001-01-01")?).to_string(), "0001-01-01")?
	expect_equal((parse_date("0001-01-01")?).weekday(), 1)?
	expect_equal((parse_date("1970-01-01")?).weekday(), 4)?
	expect_true((parse_date("2024-02-29")?).is_leap_year())?
	expect_equal((parse_date("2024-12-31")?).day_of_year(), 366)?
	expect_equal((expect_error(calendar_date(2025, 2, 29))?).kind, "EINVAL")?
	expect_equal((expect_error(calendar_date(1900, 2, 29))?).kind, "EINVAL")?
	expect_true(calendar_date(2000, 2, 29).is_ok())?
	expect_equal((expect_error(calendar_date(0, 1, 1))?).kind, "EINVAL")?
	expect_equal((expect_error(calendar_date(10000, 1, 1))?).kind, "EINVAL")?
	expect_equal((expect_error(parse_date("2026-2-01"))?).kind, "EBADMSG")?
	expect_equal((expect_error(parse_date("2025-02-29"))?).kind, "EBADMSG")?
	expect_equal((expect_error(parse_date("2026/11/30"))?).kind, "EBADMSG")?
	expect_equal((expect_error(parse_date("2026-11-30T00:00:00Z"))?).kind, "EBADMSG")?
}

test "CalendarDate arithmetic, comparison, JSON, and Timestamp conversion" {
	jan31 := parse_date("2024-01-31")?
	expect_equal((jan31.add_months(1)?).to_string(), "2024-02-29")?
	expect_equal((jan31.add_months(13)?).to_string(), "2025-02-28")?
	expect_equal((jan31.add_days(1)?).to_string(), "2024-02-01")?
	expect_equal((jan31.add_days(-31)?).to_string(), "2023-12-31")?

	leap := parse_date("2024-02-29")?
	expect_equal((leap.add_years(1)?).to_string(), "2025-02-28")?
	expect_equal((leap.add_years(4)?).to_string(), "2028-02-29")?
	expect_equal((leap.add_years(-1)?).to_string(), "2023-02-28")?
	expect_equal(leap.days_between(jan31), 29)?
	expect_equal(jan31.days_between(leap), -29)?
	expect_equal(jan31.compare(leap), -1)?
	expect_equal(leap.compare(leap), 0)?
	expect_equal(leap.compare(jan31), 1)?
	expect_equal(stringify(jan31)?, "\"2024-01-31\"")?

	ts := jan31.to_timestamp()?
	expect_equal((ts.calendar("UTC")?).calendar_date(), jan31)?

	first := parse_date("0001-01-01")?
	last := parse_date("9999-12-31")?
	expect_equal((expect_error(first.add_days(-1))?).kind, "ERANGE")?
	expect_equal((expect_error(last.add_days(1))?).kind, "ERANGE")?
	expect_equal((expect_error(first.add_months(-1))?).kind, "ERANGE")?
	expect_equal((expect_error(last.add_years(1))?).kind, "ERANGE")?

	var dates List[CalendarDate] = [leap.clone(), jan31.clone(), first.clone()]
	dates.sort((a, b) => a.compare(b))
	expect_equal(dates, [first, jan31, leap])?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0

// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Version, parse from "@std/data/semver.ms",
	expect_equal, expect_false, expect_ok, fail from "@std/test/test.ms",
)

fn failure(result &Version!) Error! {
	match result {
		ok(_) => return error(Error("accepted"))
		error(cause) => return ok(cause.clone())
	}
}

test "semver parses and formats every component" {
	version := (expect_ok(parse(text: "1.2.3-alpha.1+build.5"))?)
	expect_false(version.major != 1 or version.minor != 2 or version.patch != 3)?
	expect_equal(version.prerelease, ["alpha", "1"])?
	expect_equal(version.build, ["build", "5"])?
	expect_equal(version.to_string(), "1.2.3-alpha.1+build.5")?
	expect_equal((expect_ok(parse(text: "0.0.0"))?).to_string(), "0.0.0")?
}

test "semver rejects malformed text" {
	bad := [
		"", "1", "1.2", "1.2.3.4", "v1.2.3", " 1.2.3", "01.2.3", "1.2.-3", "1.2.3-",
		"1.2.3+", "1.2.3-01", "1.2.3-a..b", "1.2.3-a_b", "1.2.3+é"
	]
	for text in bad {
		if (
			(failure(parse(text: text))?) != Error(
				"semver: invalid data", kind: "EBADMSG"
			)
		) {
			return fail(f"category {text}")
		}
	}
}

test "semver reports numbers beyond Int" {
	(
		expect_equal(
			failure(parse(text: "99999999999999999999.0.0"))?,
			Error("semver: value out of range", kind: "ERANGE")
		)?
	)
}

test "semver orders by precedence" {
	ordered := [
		"1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
		"1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.1", "1.1.0",
		"2.0.0", "10.0.0"
	]
	var i UInt = 0

	while i < ordered.length() {
		var j UInt = 0

		while j < ordered.length() {
			var expected = 0
			if i < j { expected = -1 }
			if i > j { expected = 1 }

			left := ordered[i]
			right := ordered[j]
			if (
				(expect_ok(parse(text: left))?).compare(
					expect_ok(parse(text: right))?
				) != expected
			) {
				return fail(f"order {left} {right}")
			}

			j += 1
		}

		i += 1
	}
}

test "semver ignores build metadata and compares huge numeric identifiers" {
	a := (expect_ok(parse(text: "1.0.0+a"))?)
	b := (expect_ok(parse(text: "1.0.0+b"))?)
	expect_equal(a.compare(b), 0)?

	small := (expect_ok(parse(text: "1.0.0-99999999999999999999"))?)
	large := (expect_ok(parse(text: "1.0.0-100000000000000000000"))?)
	expect_equal(small.compare(large), -1)?
	(
		expect_equal(
			Error("semver: value out of range", kind: "ERANGE").message,
			"semver: value out of range"
		)?
	)
}

test "semver keeps hyphens in pre-release and rejects extra plus signs" {
	version := (expect_ok(parse(text: "1.2.3-alpha-1"))?)
	expect_equal(version.to_string(), "1.2.3-alpha-1")?
	(
		expect_equal(
			failure(parse(text: "1.2.3+a+b"))?,
			Error("semver: invalid data", kind: "EBADMSG")
		)?
	)
}

test "semver reads and orders calendar versions" {
	version := (expect_ok(parse(text: "2027.1.3"))?)
	expect_equal(version.major, 2027)?
	expect_equal(version.minor, 1)?
	expect_equal(version.patch, 3)?
	expect_equal(version.to_string(), "2027.1.3")?

	// The month has no leading zero, so a calendar version stays valid semver.
	(
		expect_equal(
			failure(parse(text: "2026.01.0"))?,
			Error("semver: invalid data", kind: "EBADMSG")
		)?
	)

	// Numeric order, not text order: month 9 before 11, patch 1 before 10.
	ordered := [
		"2026.9.0", "2026.11.0", "2026.11.1", "2026.11.10", "2026.12.0", "2027.1.0",
		"2027.1.3", "2027.10.0"
	]
	var i UInt = 1

	while i < ordered.length() {
		earlier := (expect_ok(parse(text: ordered[i - 1]))?)
		later := (expect_ok(parse(text: ordered[i]))?)
		if earlier.compare(later) != -1 {
			return fail(f"{ordered[i - 1]} before {ordered[i]}")
		}
		if later.compare(earlier) != 1 {
			return fail(f"{ordered[i]} after {ordered[i - 1]}")
		}
		if later.compare(later) != 0 { return fail(f"{ordered[i]} equals itself") }

		i += 1
	}
}
// expect-exit: 0
// expect-tests: passed=7 failed=0

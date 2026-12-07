// conform: tags=testing,tier-io
// conform: phase=test
import (
	namespace_dns,
	namespace_url,
	uuid_v5,
	uuid_v7,
	uuid_version from "@std/data/uuid.ms",
	token, ulid from "@std/random.ms",
	expect_equal, expect_ok, expect_true, fail from "@std/test/test.ms",
	milliseconds, now, sleep from "@std/time.ms",
)

test "uuid_v5 matches reference vectors" {
	(
		expect_equal(
			expect_ok(uuid_v5(namespace_dns, "python.org"))?,
			"886313e1-3b8a-5372-9b90-0c9aee199e5d",
		)?
	)
	(
		expect_equal(
			expect_ok(uuid_v5(namespace_url, "https://example.com/a?b=1"))?,
			"c0c04f10-f8d2-5af0-8144-36577bf29414",
		)?
	)
	(
		expect_equal(
			expect_ok(uuid_v5(namespace_dns, ""))?,
			"4ebd0208-8328-5d69-8c44-ec50939c0967",
		)?
	)
	(
		expect_equal(
			expect_ok(
				uuid_v5("00000000-0000-0000-0000-000000000000", "héllo")
			)?,
			"73447f16-bb71-5922-b638-a95b21012057",
		)?
	)
}

test "uuid_v5 accepts an uppercase namespace and rejects malformed ones" {
	(
		expect_equal(
			expect_ok(
				uuid_v5(
					"6BA7B810-9DAD-11D1-80B4-00C04FD430C8",
					"python.org",
				)
			)?,
			"886313e1-3b8a-5372-9b90-0c9aee199e5d",
		)?
	)

	for bad in [
		"", "nope", "6ba7b8109dad11d180b400c04fd430c8",
		"6ba7b810-9dad-11d1-80b4-00c04fd430cZ"
	] {
		result := uuid_v5(bad, "x")
		if _ := result { return fail(f"accepted {bad}") }
	}
}

test "uuid_version reads the version of valid text only" {
	expect_equal(uuid_version("886313e1-3b8a-5372-9b90-0c9aee199e5d"), 5)?
	expect_equal(uuid_version("886313E1-3B8A-5372-9B90-0C9AEE199E5D"), 5)?
	expect_equal(uuid_version("886313e1-3b8a-5372-1b90-0c9aee199e5d"), null)?
	expect_equal(uuid_version("not a uuid"), null)?
}

test "uuid_v7 is a version-7 uuid that sorts by creation time" {
	first := (expect_ok(uuid_v7())?)
	expect_equal(uuid_version(first), 7)?
	expect_equal(first.length(), 36)?
	void sleep(milliseconds(3)).wait()

	second := (expect_ok(uuid_v7())?)
	expect_true(first < second)?
}

test "uuid_v7 ids made back to back sort in creation order" {
	var previous = (expect_ok(uuid_v7())?)

	for round in 0..2000 {
		next := (expect_ok(uuid_v7())?)
		if not (previous < next) { return fail(f"{next} did not sort after {previous}") }

		previous = next
	}
}

test "ulid has 26 Crockford characters and sorts by creation time" {
	first := (expect_ok(ulid())?)
	expect_equal(first.length(), 26)?
	for ch in first.chars() {
		if not "0123456789ABCDEFGHJKMNPQRSTVWXYZ".contains(
			ch
		) { return fail(f"bad character {ch}") }
	}
	void sleep(milliseconds(3)).wait()

	second := (expect_ok(ulid())?)
	expect_true(first < second)?
}

test "ulid starts with the current time in milliseconds" {
	alphabet := "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
	id := (expect_ok(ulid())?)
	var millis = 0
	for ch in id.view(0, 10).chars() {
		millis = millis * 32 + (alphabet.index_of(ch) or 0)
	}

	moment := now()
	current := moment.seconds * 1000 + moment.nanos / 1000000
	expect_true((current - millis) < 5000 and millis <= current)?
}

test "token is URL-safe base64 of the requested size" {
	secret := (expect_ok(token())?)
	expect_equal(secret.length(), 43)?
	expect_equal((expect_ok(token(16))?).length(), 22)?
	expect_equal(expect_ok(token(0))?, "")?
	for ch in secret.chars() {
		if ch == "+" or ch == "/" or ch == "=" { return fail("not url safe") }
	}

	again := (expect_ok(token())?)
	expect_true(secret != again)?
}
// expect-exit: 0
// expect-tests: passed=8 failed=0

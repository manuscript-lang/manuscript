import (
	expect_equal from "@std/test/test.ms",

	redact from "./package_git.ms",
)

test "credentials in a URL are removed from git's messages" {
	expect_equal(
		redact(
			"fatal: unable to access 'https://user:secret@github.com/acme/pg.git/': 403"
		),
		"fatal: unable to access 'https://github.com/acme/pg.git/': 403",
	)?
	expect_equal(redact("no url here"), "no url here")?
}

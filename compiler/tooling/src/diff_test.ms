import (
	expect_equal from "@std/test/test.ms",

	diff_added,
	diff_parse,
	diff_path,
	diff_removed,
	diff_reverse_apply,
	diff_touched from "./diff.ms",
)

GIT := "diff --git a/a.txt b/a.txt\nindex 1..2 100644\n--- a/a.txt\n+++ b/a.txt\n@@ -1,3 +1,3 @@\n one\n-two\n+TWO\n three\n"

test "parses a git diff and its touched lines" {
	parsed := diff_parse(GIT)
	expect_equal(parsed.error, "")?
	expect_equal(parsed.files.length(), 1)?

	file := parsed.files[0]
	expect_equal(diff_path(file), "a.txt")?
	expect_equal(diff_touched(file), [2, 2])?
	expect_equal(diff_added(file), [2])?
	expect_equal(diff_removed(file)[0].text, "two")?
}

test "reverses a diff to the base text" {
	parsed := diff_parse(GIT)
	base := diff_reverse_apply("one\nTWO\nthree\n", parsed.files[0].hunks)
	expect_equal(base.error, "")?
	expect_equal(base.text, "one\ntwo\nthree\n")?
}

test "reports a head that does not match the diff" {
	parsed := diff_parse(GIT)
	base := diff_reverse_apply("one\nxxx\nthree\n", parsed.files[0].hunks)
	expect_equal(base.error, "line 2 does not match the diff")?
}

test "reads added and deleted files" {
	added := diff_parse(
		"diff --git a/n b/n\nnew file mode 100644\n--- /dev/null\n+++ b/n\n@@ -0,0 +1,1 @@\n+x\n"
	)
	expect_equal(added.error, "")?
	expect_equal(added.files[0].old, "")?
	expect_equal(diff_reverse_apply("x\n", added.files[0].hunks).text, "")?

	gone := diff_parse("--- d\n+++ /dev/null\n@@ -1,1 +0,0 @@\n-y\n")
	expect_equal(diff_path(gone.files[0]), "d")?
}

test "rejects renames, binaries and malformed hunks" {
	expect_equal(
		diff_parse("rename from a\nrename to b\n").error,
		"renamed files are not supported; produce the diff with git diff --no-renames",
	)?
	expect_equal(
		diff_parse(
			"diff --git a/x b/x\nBinary files a/x and b/x differ\n"
		).error,
		"binary diff cannot reconstruct the base; produce a text diff with git diff --text --no-renames",
	)?
	expect_equal(
		diff_parse("hello\n").error,
		"input is not a unified diff; pipe in git diff --no-renames",
	)?
	expect_equal(
		diff_parse("--- a/f\n+++ b/f\n@@ nope\n").error,
		"diff line 3: malformed hunk header",
	)?
}

test "keeps no-newline markers and quoted paths" {
	text := "diff --git \"a/s p\" \"b/s p\"\n--- \"a/s p\"\n+++ \"b/s p\"\n@@ -1 +1 @@\n-a\n\\ No newline at end of file\n+b\n"
	parsed := diff_parse(text)
	expect_equal(parsed.error, "")?
	expect_equal(diff_path(parsed.files[0]), "s p")?
	expect_equal(parsed.files[0].hunks[0].old_no_newline, true)?
	expect_equal(diff_reverse_apply("b\n", parsed.files[0].hunks).text, "a")?
}

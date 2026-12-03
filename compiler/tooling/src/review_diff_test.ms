import (
	expect_equal from "@std/test/test.ms",

	diff_parse from "./diff.ms",
	diff_setup from "./review_diff.ms",
)

HEAD := "fn a() Int => 1\nfn b() Int => 3\n"
PATCH := "--- a/src/main.ms\n+++ b/src/main.ms\n@@ -1,2 +1,2 @@\n fn a() Int => 1\n-fn b() Int => 2\n+fn b() Int => 3\n"

fn here(path String) Bool! => ok(path == "/p/src/main.ms")

fn unreadable(path String) Bool! => error(Error("permission denied"))

fn text_of(
	path String
) String? => if path == "/p/src/main.ms" { HEAD.clone() } else { null }

test "rebuilds the base of a changed source and its changed lines" {
	parsed := diff_parse(PATCH)
	setup := diff_setup(parsed.files, "/p", here, text_of)
	expect_equal(setup.error, "")?
	expect_equal(setup.input.files, 1)?
	expect_equal(setup.input.sources, 1)?
	expect_equal(setup.input.insertions, 1)?
	expect_equal(setup.input.deletions, 1)?
	expect_equal(
		setup.overlay.get("/p/src/main.ms") or "",
		"fn a() Int => 1\nfn b() Int => 2\n",
	)?

	touched := setup.input.touched[0]
	expect_equal(touched.file, "src/main.ms")?
	expect_equal(touched.lines, [2, 2])?
	expect_equal(touched.added, [2])?
	expect_equal(touched.removed.length(), 1)?
	expect_equal(touched.removed[0].text, "fn b() Int => 2")?
}

test "says when the diff does not match the tree" {
	parsed := diff_parse(PATCH)
	setup := diff_setup(parsed.files, "/p", here, path => null)
	expect_equal(setup.error, "src/main.ms: cannot open /p/src/main.ms")?
}

test "skips a file that is not a source" {
	parsed := diff_parse("--- a/notes.txt\n+++ b/notes.txt\n@@ -1 +1 @@\n-a\n+b\n")
	setup := diff_setup(parsed.files, "/p", here, text_of)
	expect_equal(setup.input.sources, 0)?
	expect_equal(setup.input.insertions, 1)?
}

test "a path that cannot be checked fails the setup with its message" {
	parsed := diff_parse(PATCH)
	setup := diff_setup(parsed.files, "/p", unreadable, text_of)
	expect_equal(setup.error, "src/main.ms: permission denied")?
}

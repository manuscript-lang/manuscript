// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	path as to_path, posix, windows from "@std/os/path.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

test "a compiled glob matches like the one-shot call" {
	g := to_path("").compile_glob("/usr/**/file*.{gz,zip}")?

	for path in ["/usr/local/share/file1.gz", "/usr/file.zip", "/usr/a/b/c/file.gz"] {
		expect_true(g.matches(path)?)?
		expect_equal(
			g.matches(path)?, to_path(path).matches_glob("/usr/**/file*.{gz,zip}")?
		)?
	}

	for path in ["/usr/local/other.gz", "/etc/file.gz", "/usr/.hidden/file.gz", ""] {
		expect_false(g.matches(path)?)?
		expect_equal(
			g.matches(path)?, to_path(path).matches_glob("/usr/**/file*.{gz,zip}")?
		)?
	}
}

test "a compiled glob reads groups, classes and long names" {
	g := to_path("").compile_glob("*(ab)+([0-9])?(x)[!z]")?
	expect_true(g.matches("abab12xq")?)?
	expect_false(g.matches("abab12xz")?)?

	deep := "a/".repeat(200) + "b"
	expect_true((to_path("").compile_glob("**/b")?).matches(deep)?)?
	expect_true((to_path("").compile_glob("a*a")?).matches("a".repeat(300))?)?
	expect_false((to_path("").compile_glob("a*b")?).matches("a".repeat(300))?)?
}

test "dialects choose the separator and bad input is EINVAL" {
	expect_true((windows("").compile_glob("C:/a/*.ms")?).matches("C:\\a\\b.ms")?)?
	expect_false((posix("").compile_glob("a/*.ms")?).matches("a\\b.ms")?)?
	expect_equal(
		to_path("").compile_glob("[").err(), Error("invalid input", kind: "EINVAL")
	)?

	g := to_path("").compile_glob("*")?
	expect_equal(g.matches("a\u{0}").err(), Error("invalid input", kind: "EINVAL"))?
	expect_equal(
		to_path("a").matches_glob("[").err(), Error("invalid input", kind: "EINVAL")
	)?
}

test "brace expansion respects escapes and character classes" {
	g1 := posix("").compile_glob("{a,\\},b}")?
	expect_true(g1.matches("a")?)?
	expect_true(g1.matches("}")?)?
	expect_true(g1.matches("b")?)?
	expect_false(g1.matches("c")?)?

	g2 := posix("").compile_glob("{a,[}],b}")?
	expect_true(g2.matches("}")?)?
	expect_true(g2.matches("b")?)?

	g3 := posix("").compile_glob("{a\\,b,c}")?
	expect_true(g3.matches("a,b")?)?
	expect_true(g3.matches("c")?)?
	expect_false(g3.matches("a")?)?

	g4 := posix("").compile_glob("{a,[,],b}")?
	expect_true(g4.matches(",")?)?
	expect_true(g4.matches("b")?)?
}

// expect-exit: 0
// expect-tests: passed=4 failed=0

test "a glob reads multibyte characters as one character each" {
	question := to_path("").compile_glob("a?z")?
	expect_true(question.matches("aéz")?)?
	expect_true(question.matches("a€z")?)?
	expect_true(question.matches("a😀z")?)?
	expect_false(question.matches("aaaz")?)?

	range := to_path("").compile_glob("[à-ÿ]x")?
	expect_true(range.matches("éx")?)?
	expect_false(range.matches("ex")?)?
}

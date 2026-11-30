// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_true from "@std/test/test.ms"

test "String.reserve preserves empty string semantics and grows cleanly" {
	var out = ""
	out.reserve(256)
	expect_true(out.is_empty())?
	expect_equal(out.length(), 0)?
	expect_equal(out, "")?

	var seen = Set[String]()
	seen.add(out.clone())
	expect_true(seen.contains(""))?

	for i in 0..32 {
		out += f"{i},"
	}
	expect_true(out.starts_with("0,1,2,"))?
	expect_true(out.ends_with(",31,"))?
}

test "String.reserve preserves existing ASCII and UTF-8 text" {
	var ascii = "hello"
	ascii.reserve(128)
	expect_equal(ascii, "hello")?
	ascii += " world"
	expect_equal(ascii, "hello world")?

	var utf8 = "café"
	utf8.reserve(64)
	expect_equal(utf8, "café")?
	utf8 += " ☕"
	expect_equal(utf8, "café ☕")?
}

test "String.reserve ignores non-positive and small hints and handles repeated calls" {
	var text = "abc"
	text.reserve(-10)
	text.reserve(0)
	text.reserve(8)
	text.reserve(64)
	text.reserve(32)
	text.reserve(128)
	expect_equal(text, "abc")?

	var unused = ""
	unused.reserve(512)
	expect_equal(unused.length(), 0)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0

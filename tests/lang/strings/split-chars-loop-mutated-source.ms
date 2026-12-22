// conform: tags=strings,tier-core
// conform: phase=test
// Streaming `for p in text.split(sep)` must fall back to the snapshot list when `sep`
// is mutated, passed as `var`, or moved inside the loop, and preserve edge cases.
import expect_equal from "@std/test/test.ms"

fn append_bang(var s &String) Void {
	s += "!"
}

fn consume(s String) UInt {
	return s.length()
}

test "split loop preserves snapshot when separator is assigned" {
	text := "a,b,c"
	var sep = ","
	var out = ""

	for p in text.split(sep) {
		out += f"[{p}]"
		sep = ":"
	}

	expect_equal(out, "[a][b][c]")?
	expect_equal(sep, ":")?
}

test "split loop preserves snapshot when separator is appended" {
	text := "a,b,c"
	var sep = ","
	var out = ""

	for p in text.split(sep) {
		out += f"[{p}]"
		sep += ","
	}

	expect_equal(out, "[a][b][c]")?
	expect_equal(sep, ",,,,")?
}

test "split loop preserves snapshot when separator is passed as var" {
	text := "a,b,c"
	var sep = ","
	var out = ""

	for p in text.split(sep) {
		out += f"[{p}]"
		append_bang(sep)
	}

	expect_equal(out, "[a][b][c]")?
	expect_equal(sep, ",!!!")?
}

test "split loop preserves snapshot when separator is moved before break" {
	text := "a,b,c"
	sep := ",".clone()
	var out = ""

	for p in text.split(sep) {
		out += f"[{p}]"
		_ := consume(sep)
		break
	}

	expect_equal(out, "[a]")?
}

test "chars and split loops handle utf8 and empty edge cases" {
	var chars = ""
	for c in "aé€🎉z".chars() {
		chars += f"({c})"
	}
	expect_equal(chars, "(a)(é)(€)(🎉)(z)")?

	var empty_chars = 0
	for _c in "".chars() {
		empty_chars += 1
	}
	expect_equal(empty_chars, 0)?

	var parts = ""
	for p in "a,,b,".split(",") {
		parts += f"[{p}]"
	}
	expect_equal(parts, "[a][][b][]")?

	var empty_sep = ""
	for p in "aé".split("") {
		empty_sep += f"[{p}]"
	}
	expect_equal(empty_sep, "[a][é]")?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0

// conform: tags=lists,stdlib-testing,testing,strings,tier-stdlib
// conform: phase=test,parse
import (
	BytesBuilder from "@std/bytes.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

type Node {
	name String
}

test "append_all moves elements that are not clonable" {
	var nodes = [Node(name: "a")]
	nodes.append_all([Node(name: "b"), Node(name: "c")])
	expect_equal(nodes.length(), 3)?
	expect_equal(nodes[2].name, "c")?
}

test "drain moves a range out and closes the gap" {
	var xs = [1, 2, 3, 4, 5]
	taken := xs.drain(1, 3)
	expect_equal(taken, [2, 3])?
	expect_equal(xs, [1, 4, 5])?

	empty := xs.drain(1, 1)
	expect_true(empty.is_empty())?

	rest := xs.drain(0, 3)
	expect_equal(rest, [1, 4, 5])?
	expect_true(xs.is_empty())?
}

test "bytes and strings change owner" {
	text := "hello, ownership transfer across the inline limit"
	bytes := text.to_bytes().decode_utf8() or ""
	expect_equal(bytes, text)?

	round := bytes.to_bytes().decode_utf8() or ""
	expect_equal(round, text)?
	expect_equal("hi".to_string().to_bytes().length(), 2)?

	var bad = BytesBuilder()
	bad.append(255)
	expect_null_text(bad.build().decode_utf8())?
}

test "builder length, clear, reserve, get, set and view" {
	var out = BytesBuilder()
	out.reserve(32)
	out.append_uint32_le(0)
	out.append(104)
	out.append(105)
	out.set(0, 2)
	expect_equal(out.length(), 6)?
	expect_equal(out.get(0), 2)?
	expect_equal(out.get(out.length() - 1), 105)?
	expect_equal(out.view(4, 6).decode_utf8() or "", "hi")?
	out.clear()
	expect_equal(out.length(), 0)?
	for ignored in 0..40 { out.append(97) }

	text := out.drain().decode_utf8() or ""
	expect_equal(text.length(), 40)?
	expect_equal(out.length(), 0)?
}

fn expect_null_text(value &String?) Void! {
	expect_true(value == null)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
